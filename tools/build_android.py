"""Compile a game's statically lifted code, its game layer and the Win32 host into an ARM64 library or executable.

The game repository and its settings come from tools/port.py (android/game/build.json)."""
import argparse
from concurrent.futures import ThreadPoolExecutor, as_completed
import hashlib
import json
import os
from pathlib import Path
import re
import subprocess
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
import port
# The lifter's passes (x87 slots and locals, call protocol, function coverage), held as a git subtree.
sys.path.insert(0, str(port.LIFTER / "tools"))
import x87_slots

# Lifted modules whose functions keep their x87 stack in C locals (x86-recomp-lifter's x87_slots.py), from
# build.json "x87_slot_modules": typically the game's own scalar float code and middleware with x87-free
# interfaces. A function with another x87 interface keeps the global window; so do CRT math helpers, whose
# interfaces are x87 values. The rewrite needs the game's own proven summaries: leave it empty until then.
X87_SLOT_MODULES = tuple(port.BUILD.get("x87_slot_modules", ()))
# These native entries preserve the lifted summary's caller-visible contract (0x17, flags dead).
NATIVE_CALL_CONTRACT = set()
# Generated sources over these sizes (bytes) compile at a lower level, largest first.
# Lifted bodies longer than this many lines are compiled without optimisation (clang's optnone), the rest at
# -O2 (build.json "optnone_lines" per module, "optnone_default"): giant bodies, mostly copies decoded from inside
# other bodies or data decoded as code (a CRT's .text), can take clang hours at -O2. Real functions are short.
OPTNONE_LINES = dict(port.BUILD.get("optnone_lines", {}))
OPTNONE_DEFAULT = int(port.BUILD.get("optnone_default", 12000))
FUNCTION_START = re.compile(r'^void sub_[0-9A-F]{8}\(void\) \{$', re.M)


# Instructions no Win32 game executes: a lifted body that contains one (as a trap) was decoded from data (strings,
# tables the VC9 linker keeps in .text, bytes after a jump table) rather than from code.
JUNK_TRAP = re.compile(r'void_lift_trap\(0x[0-9A-F]+u, "(arpl|insb|insd|insw|outsb|outsw|outsd|in|out|hlt|iretd|'
                       r'ljmp|lcall|bound|aas|aaa|daa|das|sldt|cli|sti|int1|into|salc)\b')


def optnone_giants(text, limit):
    """Bodies over `limit` lines: a junk one (JUNK_TRAP) becomes a trapping stub, any other is marked optnone.

    Returns (text, optnone count, stub count). A stub stops with the body's VA if anything ever calls it: the same
    end its junk instructions would have reached, but at entry and named. 447 of the 511 giant bodies were junk."""
    starts = [m.start() for m in FUNCTION_START.finditer(text)]
    if not starts:
        return text, 0, 0
    marked, stubbed = [], []
    for begin, end in zip(starts, starts[1:] + [len(text)]):
        if text.count("\n", begin, end) > limit:
            junk = os.environ.get("PORT_NO_JUNK_STUBS") != "1" and JUNK_TRAP.search(text, begin, end)
            (stubbed if junk else marked).append((begin, end))
    edits = sorted([(b, e, "stub") for b, e in stubbed] + [(b, e, "optnone") for b, e in marked], reverse=True)
    for begin, end, kind in edits:
        if kind == "optnone":
            text = text[:begin] + "__attribute__((optnone, noinline)) " + text[begin:]
        else:
            name = text[begin + 5:begin + 17]
            text = (text[:begin] + "void " + name + "(void) { void_lift_trap(0x" + name[4:] + "u, "
                    "\"junk body: data decoded as code (tools/build_android.py JUNK_TRAP)\"); }\n\n" + text[end:])
    return text, len(marked), len(stubbed)

GIANT_OR_BODY = re.compile(r'^(?:__attribute__\(\(optnone, noinline\)\) )?void sub_[0-9A-F]{8}\(void\) \{$', re.M)


def split_giants(text):
    """(text without its optnone giants, a source of the giants alone). The giants need -Dalways_inline=noinline
    (see the caller); in their own translation unit that no longer turns every other body of a big source into
    out-of-line recomp_cpu() calls (the CRI video decoder spent ~30% of its time in them). Generated sources hold
    only their includes and the bodies, so the prelude before the first body goes to both."""
    starts = [m.start() for m in GIANT_OR_BODY.finditer(text)]
    prelude = text[:starts[0]]
    rest, giants = [prelude], [prelude]
    for begin, end in zip(starts, starts[1:] + [len(text)]):
        (giants if text.startswith("__attribute__((optnone", begin) else rest).append(text[begin:end])
    return "".join(rest), "".join(giants)


# Paths below are the game repository's (tools/port.py).
ROOT = port.GAME
# The shared native libraries (DXVK and its bridge, Turnip, vkd3d-shader, OpenAL Soft), held as a git subtree.
NATIVE = port.NATIVE
# The game layer (android/game): its C sources are built with the host's; build.json names the lifted bodies it
# wraps (direct calls reach __wrap_<name>, which calls __real_<name>) and those whose callers may share a unit.
HOST_DIRS = [port.HOST / "host", ROOT / "android/game"]
GAME_BUILD = port.BUILD
WRAPS = list(GAME_BUILD["wraps"])
SAME_UNIT_WRAPS = list(GAME_BUILD.get("same_unit_wraps", []))


def host_c_sources():
    """The host's C sources and the game layer's."""
    return sorted(source for folder in HOST_DIRS for source in folder.glob("*.c"))

# The inputs of the three optimisations of the lifted code that are on by default (see apply_protocol_defaults):
# a ext/x86-recomp-lifter/tools/call_protocol.py summary and a ext/x86-recomp-lifter/tools/x87_locals.py plan (both made on first use, about 15 minutes, from
# the same PE images and generated sources the build compiles) and a list of warm bodies (--warm-functions).
DEFAULT_CALL_PROTOCOL = ROOT / "build/call-protocol-v2/summary.json"
DEFAULT_X87_LOCALS = ROOT / "build/call-protocol-v2/x87-v3.json"
SDK = port.android_sdk()
MOJO_SOURCES = ["mojoshader.c", "mojoshader_common.c", "mojoshader_assembler.c",
                "mojoshader_preprocessor.c", "mojoshader_lexer.c",
                "profiles/mojoshader_profile_common.c", "profiles/mojoshader_profile_glsl.c",
                "profiles/mojoshader_profile_d3d.c", "profiles/mojoshader_profile_bytecode.c"]


def sha(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


DISPATCH_ADD = re.compile(r'void_dispatch_add\(\s*([A-Za-z_][A-Za-z0-9_]*|0x[0-9A-Fa-f]+)u?\s*,')
NAMED_VA = r'(?:#define\s+{0}\s+|\b{0}\s*=\s*)(0x[0-9A-Fa-f]+)u?\b'


def host_overrides(host_sources):
    """Guest VAs the host replaces through void_dispatch_add, as lifted names.

    Callers of these bodies keep the full call protocol: the host replacement may read any register."""
    names = set()
    for source in host_sources:
        text = source.read_text(encoding="utf-8", errors="replace")
        for token in DISPATCH_ADD.findall(text):
            if token.startswith("0x"):
                names.add("sub_%08X" % int(token, 16))
                continue
            if token in ("va", "old"):
                continue   # core.c's own registration helpers
            match = re.search(NAMED_VA.format(re.escape(token)), text)
            if not match:
                raise ValueError(f"{source.name}: cannot resolve the address of void_dispatch_add({token}, ...)")
            names.add("sub_%08X" % int(match[1], 16))
    return names


def native_same_unit_calls(text, module):
    # --wrap only redirects undefined symbols; a call beside its definition can be bound or inlined first.
    defined = set(re.findall(r'^void (sub_[0-9A-F]{8})\(void\) \{', text, re.M))
    local = [name for name in SAME_UNIT_WRAPS if name in defined]
    if not local:
        return text, 0
    called = set()
    def redirect(match):
        called.add(match[1])
        return 'RECOMP_CALL(__wrap_' + match[1] + ')'
    rewritten, count = re.subn(r'\bRECOMP_CALL\((' + '|'.join(local) + r')\)', redirect, text)
    if not count:
        return text, 0
    declarations = ''.join('extern void __wrap_' + name + '(void);\n' for name in sorted(called))
    return declarations + rewritten.replace('#include "functions.h"', f'#include "{module}/functions.h"', 1), count


def validate_native_call_contract(protocol):
    for name in NATIVE_CALL_CONTRACT:
        if protocol.call_masks(name) != (0x17, 0x17, 0) or name in protocol.flags_out:
            raise ValueError("Native call contract differs from the proven summary: " + name)


def native_dependencies(prepare=False):
    if prepare:
        for tool in ("fetch_sources.py", "build_native_audio.py", "build_dxvk.py", "build_turnip.py", "build_vkd3d.py"):
            subprocess.run([sys.executable, str(NATIVE / "tools" / tool)], cwd=NATIVE, check=True)
    pinned, runtime = {}, {}

    def pin(path, expected):
        if not path.is_file() or sha(path) != expected:
            raise ValueError(f"Native dependency hash mismatch or missing file: {path}")
        pinned[path] = expected

    def library(path, expected):
        pin(path, expected)
        data = path.read_bytes()[:20]
        if data[:6] != b"\x7fELF\x02\x01" or int.from_bytes(data[18:20], "little") != 183:
            raise ValueError(f"Native runtime must be little-endian AArch64 ELF64: {path}")
        if path.name in runtime and sha(runtime[path.name]) != expected:
            raise ValueError(f"Conflicting native runtime libraries: {path.name}")
        runtime[path.name] = path

    audio_manifest = NATIVE / "dependencies-audio.json"
    audio = json.loads((NATIVE / "build/native-audio/build-receipt.json").read_text())
    pin(audio_manifest, audio["manifest_sha256"])
    pin(NATIVE / "tools/build_native_audio.py", audio["tool_sha256"])
    for name, expected in audio["runtime"].items():
        library(NATIVE / "build/native-audio/runtime" / name, expected)
    licenses = []
    for name, expected in audio["licenses"].items():
        path = NATIVE / "build/native-audio/licenses" / name
        pin(path, expected)
        licenses.append(path)
    dxvk = json.loads((NATIVE / "build/dxvk/build-receipt.json").read_text())
    pin(NATIVE / "tools/build_dxvk.py", dxvk["build_tool_sha256"])
    pin(NATIVE / "dxvk/wsi_android.cpp", dxvk["wsi_sha256"])
    for name in ("dxvk/bridge.cpp", "tools/generate_dxvk_bridge.py", "build/dxvk/guest_methods.inc"):
        path = NATIVE / name
        pinned[path] = sha(path)
    for item in dxvk["outputs"]:
        path = NATIVE / item["path"]
        if path.suffix == ".so":
            library(path, item["sha256"])
        else:
            pin(path, item["sha256"])
    archive = NATIVE / "build/dxvk/libport_dxvk.a"
    if archive not in pinned or set(runtime) != {"libopenal.so", "libc++_shared.so", "libdxvk_d3d9.so"}:
        raise ValueError("Native bundle lacks the audio runtime, DXVK D3D9 or its COM adapter")
    turnip = json.loads((NATIVE / "build/turnip-runtime/build-receipt.json").read_text())
    pin(NATIVE / "tools/build_turnip.py", turnip["build_tool_sha256"])
    pin(NATIVE / "dependencies-turnip.json", turnip["input_pins_sha256"])
    pinned[NATIVE / "dxvk/turnip.inc"] = sha(NATIVE / "dxvk/turnip.inc")
    pinned[NATIVE / "dxvk/query_wait.inc"] = sha(NATIVE / "dxvk/query_wait.inc")
    for item in turnip["outputs"]:
        library(NATIVE / item["path"], item["sha256"])
    for item in turnip["licenses"]:
        path = NATIVE / item["path"]
        pin(path, item["sha256"])
        licenses.append(path)
    for name in ("LICENSE", "include/native/directx/COPYING.MinGW-w64.txt"):
        path = NATIVE / "reference/dxvk" / name
        pinned[path] = sha(path)
        licenses.append(path)
    # vkd3d-shader: the device's HLSL compiler (ext/android-win32-d3d9-host/host/hlsl_vkd3d.c), linked into the game's library.
    vkd3d = json.loads((NATIVE / "build/vkd3d/receipt.json").read_text(encoding="utf-8"))
    pin(NATIVE / "tools/build_vkd3d.py", vkd3d["tool_sha256"])
    pin(NATIVE / "dependencies-vkd3d.json", vkd3d["manifest_sha256"])
    pin(NATIVE / vkd3d["library"], vkd3d["sha256"])
    for name, digest in vkd3d["headers"].items():
        pin(NATIVE / name, digest)
    for name in vkd3d["licenses"]:
        pinned[NATIVE / name] = sha(NATIVE / name)
        licenses.append(NATIVE / name)
    return runtime, pinned, licenses


def apply_protocol_defaults(parser, args):
    """The masked call protocol, the warm bodies' site caches and the x87 locals are on unless opted out.

    Only a plain build of the game: a --generated tree other than the game's has no analysis to use, and the
    investigation builds keep the full protocol, because their call and function rings are filled by
    RECOMP_CALL/RECOMP_ICALL and not by the masked RECOMP_CALL_P forms (recomp_types.h). Those builds still
    take the three options when they are named explicitly.
    """
    # The call-protocol summary and the x87 plan are made from the game's images on first use (the masked protocol
    # has saved 4-7% CPU on a game's two busiest threads). A warm-functions list is not a default until the game has
    # a census of its own (--function-coverage).
    plain = args.generated.resolve() == (ROOT / "generated").resolve() and not (args.diagnostics or args.function_coverage)
    defaults = [("call_protocol", DEFAULT_CALL_PROTOCOL), ("x87_locals", DEFAULT_X87_LOCALS)]
    if args.warm_functions is not None and args.no_warm_functions:
        parser.error("--warm-functions and --no-warm-functions exclude each other")
    for name, default in defaults:
        if getattr(args, name) is not None and getattr(args, "no_" + name):
            parser.error(f"--{name.replace('_', '-')} and --no-{name.replace('_', '-')} exclude each other")
    # What the masked protocol needs follows it: --no-call-protocol alone also turns off the other two.
    if plain and not args.no_call_protocol:
        for name, default in defaults:
            if getattr(args, name) is None and not getattr(args, "no_" + name):
                setattr(args, name, default)
    for name, _ in defaults:
        path = getattr(args, name)
        if path is not None and not path.is_file() and not make_protocol_input(path):
            parser.error(f"--{name.replace('_', '-')}: missing file {path}")


def make_protocol_input(path):
    """Creates a missing default analysis file: the same tool and inputs the build would use by hand."""
    tools = {DEFAULT_CALL_PROTOCOL: "call_protocol.py", DEFAULT_X87_LOCALS: "x87_locals.py"}
    tool = tools.get(path)
    if tool is None:
        return False
    print(f"{path.relative_to(ROOT)} is missing: running ext/x86-recomp-lifter/tools/{tool} (about 15 minutes)", flush=True)
    subprocess.run([sys.executable, str(port.LIFTER / "tools" / tool), "--out", str(path)], cwd=ROOT, check=True)
    return path.is_file()


def generated_sources(folder):
    if folder == ROOT / "build/host-smoke":
        return [folder / "dispatch.c"], {}
    specs = json.loads((ROOT / "config/modules.json").read_text())["modules"]
    included = re.findall(r'^\s*\{\s*"([^"]+)"', (folder / "modules.inc").read_text(), re.M)
    by_file = {row["file"]: row for row in specs}
    if not included or len(set(included)) != len(included) or set(included) - by_file.keys():
        raise ValueError("Generated module list is empty, duplicated or unknown")
    if not any(by_file[name].get("exe") for name in included):
        raise ValueError("Generated module list has no executable")
    sources, pinned = [folder / "dispatch.c"], {}
    for name in included:
        spec = by_file[name]
        directory = folder / spec["name"]
        report_path = directory / "report.json"
        report = json.loads(report_path.read_text())
        if report.get("status") != "GENERATED":
            raise ValueError(f"Static generation is incomplete: {name}")
        image = folder / "input" / spec["file"]
        if sha(image) != report.get("image_sha256") or report.get("original_sha256") != spec["sha256"]:
            raise ValueError(f"Generated input hash differs from its report: {name}")
        pinned[image] = sha(image)
        pinned[report_path] = sha(report_path)
        for relative in report["sources"]:
            source = (directory / relative).resolve()
            if source.parent != directory or source.suffix != ".c" or not source.is_file():
                raise ValueError(f"Invalid generated source: {relative}")
            sources.append(source)
    pinned[folder / "modules.inc"] = sha(folder / "modules.inc")
    pinned[folder / "dispatch.c"] = sha(folder / "dispatch.c")
    return sources, pinned


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--generated", type=Path, default=ROOT / "generated")
    parser.add_argument("--output", type=Path, default=ROOT / f"build/android/{port.LIBRARY}-arm64")
    parser.add_argument("--jobs", type=int, default=min(8, os.cpu_count() or 1))
    parser.add_argument("--shared", action="store_true", help="Build the APK's lib<library>.so")
    parser.add_argument("--diagnostics", action="store_true", help="Record guest function/call rings for crash investigations")
    parser.add_argument("--function-coverage", action="store_true", help="Record exact guest function-entry sets in a diagnostic build")
    parser.add_argument("--rt-check", action="store_true",
                        help="Check that every GL call of the D3D9 files runs on the render thread (d3d9_thread.inc)")
    parser.add_argument("--call-protocol", type=Path, metavar="SUMMARY",
                        help="Local guest registers with the masked call protocol of this ext/x86-recomp-lifter/tools/call_protocol.py summary; "
                             "on by default (build/call-protocol-v2/summary.json), see --no-call-protocol")
    parser.add_argument("--no-call-protocol", action="store_true",
                        help="Keep the full call protocol (and with it no --warm-functions or --x87-locals)")
    parser.add_argument("--warm-functions", type=Path, metavar="LIST",
                        help="With the call protocol: per-site indirect-call caches in the bodies named here (one per "
                             "line)")
    parser.add_argument("--no-warm-functions", action="store_true", help="The shared resolve cache for every body")
    parser.add_argument("--protocol-check", action="store_true",
                        help="With the call protocol: log every callee that changes registers its summary preserves")
    parser.add_argument("--x87-locals", type=Path, metavar="PLAN",
                        help="With the call protocol: the x87 stack in C locals for every body this ext/x86-recomp-lifter/tools/x87_locals.py "
                             "plan places, where ext/x86-recomp-lifter/tools/x87_slots.py kept the window; on by default "
                             "(build/call-protocol-v2/x87-v3.json)")
    parser.add_argument("--no-x87-locals", action="store_true", help="ext/x86-recomp-lifter/tools/x87_slots.py's result only")
    parser.add_argument("--no-threaded", action="store_true",
                        help="One machine lock for all lifted code (no RECOMP_THREADED): guest threads take turns")
    args = parser.parse_args()
    apply_protocol_defaults(parser, args)
    if args.protocol_check and not args.call_protocol:
        parser.error("--protocol-check needs --call-protocol")
    if args.x87_locals and not args.call_protocol:
        parser.error("--x87-locals needs --call-protocol")
    if args.jobs < 1:
        parser.error("--jobs must be positive")
    runtime, native_pinned, _ = native_dependencies(prepare=True)
    ndk = port.android_ndk()
    clang = ndk / "toolchains/llvm/prebuilt/windows-x86_64/bin/clang.exe"
    if not clang.is_file():
        parser.error(f"NDK compiler not found: {clang}")
    generated = args.generated.resolve()
    if not (generated / "modules.inc").is_file():
        parser.error(f"missing module list {generated / 'modules.inc'}")
    lifted, pinned = generated_sources(generated)
    pinned.update(native_pinned)
    out = args.output.resolve()
    if args.shared and out == ROOT / f"build/android/{port.LIBRARY}-arm64":
        out = ROOT / "build/android" / port.LIBRARY_FILE
    out.parent.mkdir(parents=True, exist_ok=True)
    host_sources = host_c_sources()
    coverage = None
    if args.function_coverage:
        from function_coverage import CoveragePlan
        coverage = CoveragePlan.create(generated, lifted, host_sources, WRAPS, out.parent / "function_coverage")
    compiler = subprocess.check_output([str(clang), "--version"], text=True)
    # ARMv8.2 (LSE atomics inline instead of the outline __aarch64_* helpers): every 64-bit Android SoC since 2018,
    # the Retroid Pocket 5's Snapdragon 865 included; an ARMv8.0-only device (Cortex-A53/A73 alone) would not run it.
    common = ["--target=aarch64-linux-android29", "-march=armv8.2-a", "-O2", "-fno-strict-aliasing", "-fwrapv",
              "-fvisibility=hidden", "-fPIC", "-ffp-contract=off", "-fno-math-errno", "-g0",
              "-DRECOMP_X87_WINDOW", "-DRECOMP_PLAIN_STACK", *([] if args.no_threaded else ["-DRECOMP_THREADED"]),
              "-Iext/android-win32-d3d9-host/runtime", "-Iext/android-win32-d3d9-host/host", "-Iandroid/game",
              "-I" + str(generated), "-Iext/android-win32-d3d9-host/reference/mojoshader"]
    if args.diagnostics:
        common += ["-DRECOMP_TRACE", "-DRECOMP_CALL_DIAG"]
    if coverage:
        common += ["-DVOID_FUNCTION_COVERAGE", "-I" + str(coverage.output), "-I" + str(port.LIFTER / "tools")]
    # The APK define is read by host files only: it stays out of the lifted bodies' flags and cache keys.
    app_flags = ["-DPORT_ANDROID_APP"] if args.shared else []
    headers = sorted((ROOT / "android").rglob("*.h")) + sorted(generated.rglob("*.h"))
    headers += [generated / "modules.inc", port.HOST / "reference/dlmalloc/malloc.c"]
    headers += sorted((port.HOST / "reference/mojoshader").rglob("*.h"))
    if coverage:
        headers += [coverage.header, port.LIFTER / "tools/function_coverage_runtime.h"]
    inputs = hashlib.sha256((str(clang) + compiler).encode())
    for path in headers:
        inputs.update(str(path).encode())
        inputs.update(path.read_bytes())
    base_digest = inputs.digest()
    # A lifted body sees only the runtime headers and its own module's functions.h: its cache key leaves out the
    # host's headers and the other modules, so a host fix or another module's lift does not rebuild the game.
    generated_inputs = hashlib.sha256((str(clang) + compiler).encode())
    for path in sorted((port.HOST / "runtime").glob("*.h")):
        generated_inputs.update(str(path).encode())
        generated_inputs.update(path.read_bytes())
    generated_digest = generated_inputs.digest()
    tasks = []
    generated_flags = common + ["-w", "-DRECOMP_GENERATED_CODE", "-DRECOMP_GUEST_STATE_SEPARATE",
                                "-mllvm", "-basic-aa-separate-storage", "-include",
                                str(port.HOST / "runtime/guest_state_prefix.h")]
    protocol = None
    protocol_counts = [0, 0]
    if args.call_protocol:
        from protocol_transform import Protocol, apply_protocol
        summary = args.call_protocol.resolve()
        protocol_full = (set(WRAPS) | host_overrides(host_sources)) - NATIVE_CALL_CONTRACT
        warm = set()
        if args.warm_functions:
            warm = {line.strip() for line in args.warm_functions.read_text(encoding="utf-8").splitlines()
                    if line.strip().startswith("sub_")}
            pinned[args.warm_functions.resolve()] = sha(args.warm_functions.resolve())
        protocol = Protocol(summary, full=protocol_full, warm=warm, masked_native=NATIVE_CALL_CONTRACT)
        validate_native_call_contract(protocol)
        pinned[summary] = sha(summary)
        pinned[port.LIFTER / "tools/protocol_transform.py"] = sha(port.LIFTER / "tools/protocol_transform.py")
        generated_flags += ["-DRECOMP_LOCAL_REGS"] + (["-DRECOMP_PROTOCOL_CHECK"] if args.protocol_check else [])
    x87_plan = None
    if args.x87_locals:
        import x87_locals
        x87_plan = x87_locals.Plan(args.x87_locals.resolve())
        pinned[args.x87_locals.resolve()] = sha(args.x87_locals.resolve())
        pinned[port.LIFTER / "tools/x87_locals.py"] = sha(port.LIFTER / "tools/x87_locals.py")
    # The rewritten sources are made from the game's lifted code: generated into the build tree only.
    # x87_slots/manifest.json remembers, per lifted source and x87_slots.py version, what the rewrite
    # gave, so an unchanged source is not analysed again.
    x87_counts = [0, 0]
    x87_dir = out.parent / "x87_slots"
    x87_manifest_path = x87_dir / "manifest.json"
    x87_tool = sha(port.LIFTER / "tools/x87_slots.py")
    try:
        x87_manifest = json.loads(x87_manifest_path.read_text(encoding="utf-8"))
    except (OSError, ValueError):
        x87_manifest = {}
    x87_next = {}
    native_calls = 0
    optnone_counts = [0, 0]
    junk_stubs = 0
    protocol_modules = {row["name"] for row in json.loads((ROOT / "config/modules.json").read_text())["modules"]}
    # Modules that define a same-unit wrap target (their functions.h declares it): only their calls are rewritten.
    same_unit_modules = {header.parent.name for header in generated.glob("*/functions.h")
                         if any(name in header.read_text(encoding="utf-8", errors="replace") for name in SAME_UNIT_WRAPS)}
    for source in lifted:
        module = source.parent.name
        if source.parent.name in X87_SLOT_MODULES and source.parent.parent == generated:
            key = source.relative_to(generated).as_posix()
            target = x87_dir / source.parent.name / source.name
            source_sha = sha(source)
            known = x87_manifest.get(key)
            if (known and known["source"] == source_sha and known["tool"] == x87_tool and
                    (not known["rewritten"] or (target.is_file() and sha(target) == known["target"]))):
                rewritten, kept = known["rewritten"], known["kept"]
            else:
                text, rewritten, kept = x87_slots.transform_file(source.read_text(encoding="utf-8"), source.parent.name)
                if rewritten:
                    target.parent.mkdir(parents=True, exist_ok=True)
                    if not target.is_file() or target.read_text(encoding="utf-8") != text:
                        target.write_text(text, encoding="utf-8", newline="\n")
            x87_next[key] = {"source": source_sha, "tool": x87_tool, "rewritten": rewritten, "kept": kept,
                             "target": sha(target) if rewritten else None}
            x87_counts[0] += rewritten
            x87_counts[1] += kept
            # A file with nothing rewritten keeps its own path, so its cached object stays valid.
            if rewritten:
                source = target
        if module in same_unit_modules:
            text, count = native_same_unit_calls(source.read_text(encoding="utf-8"), module)
            if count:
                target = out.parent / "native_calls" / module / source.name
                target.parent.mkdir(parents=True, exist_ok=True)
                if not target.is_file() or target.read_text(encoding="utf-8") != text:
                    target.write_text(text, encoding="utf-8", newline="\n")
                source = target
                native_calls += count
        if protocol and source != generated / "dispatch.c" and module in protocol_modules:
            original = source.read_bytes()
            text = apply_protocol(original, protocol, module)
            if x87_plan is not None:
                # After the protocol: the rewrite spills x87 values around RECOMP_CALL_P.
                text = x87_locals.apply_x87(text, x87_plan)
            if text != original:
                # The copy lives outside the module folder: name the module's header explicitly.
                text = text.replace(b'#include "functions.h"', b'#include "' + module.encode() + b'/functions.h"', 1)
                target = out.parent / "protocol" / module / source.name
                target.parent.mkdir(parents=True, exist_ok=True)
                if not target.is_file() or target.read_bytes() != text:
                    target.write_bytes(text)
                source = target
                protocol_counts[0] += 1
            else:
                protocol_counts[1] += 1
        if coverage:
            text, count = coverage.instrument_generated(source.read_text(encoding="utf-8"), module)
            if count:
                source = coverage.write_copy(text, "generated", module, source.name)
        flags = generated_flags
        if source != generated / "dispatch.c" and source.stat().st_size > (1 << 20):
            text, count, stubs = optnone_giants(source.read_text(encoding="utf-8"),
                                                OPTNONE_LINES.get(module, OPTNONE_DEFAULT))
            junk_stubs += stubs
            if count or stubs:
                text = text.replace('#include "functions.h"', '#include "' + module + '/functions.h"', 1)
                target = out.parent / "optnone" / module / source.name
                target.parent.mkdir(parents=True, exist_ok=True)
                giants = None
                if count:
                    text, giants = split_giants(text)
                if not target.is_file() or target.read_text(encoding="utf-8") != text:
                    target.write_text(text, encoding="utf-8", newline="\n")
                source = target
                optnone_counts[0] += 1
                optnone_counts[1] += count
                # The runtime's always_inline helpers (recomp_cpu() at every register access) still inline into
                # optnone bodies, where nothing folds them: msvcp90's 15,000-line junk bodies then took clang over
                # 45 minutes. In the giants' own source they are ordinary calls (the giant bodies are mostly never
                # run); the rest of the original source keeps them inline.
                if giants:
                    giant_source = target.with_name(target.stem + "_giants.c")
                    if not giant_source.is_file() or giant_source.read_text(encoding="utf-8") != giants:
                        giant_source.write_text(giants, encoding="utf-8", newline="\n")
                    tasks.append((giant_source, flags + ["-Dalways_inline=noinline"]))
        tasks.append((source, common + ["-w", "-DRECOMP_GENERATED_CODE"]
                      if source == generated / "dispatch.c" else flags))
    if x87_next != x87_manifest:
        x87_dir.mkdir(parents=True, exist_ok=True)
        x87_manifest_path.write_text(json.dumps(x87_next, indent=1, sort_keys=True) + "\n", encoding="utf-8")
    print(f"x87 stack in locals: {x87_counts[0]} functions, {x87_counts[1]} keep the window", flush=True)
    print(f"native calls within their original translation unit: {native_calls}", flush=True)
    print(f"unoptimised giant bodies: {optnone_counts[1]} in {optnone_counts[0]} sources; "
          f"junk bodies stubbed: {junk_stubs}", flush=True)
    if protocol:
        print(f"masked call protocol: {protocol_counts[0]} sources rewritten, {protocol_counts[1]} unchanged; "
              f"{len(protocol.full)} bodies keep the full protocol, {len(protocol.full_slots)} import slots", flush=True)
    host_copies = set()
    for source in host_sources:
        flags = common + app_flags + ["-std=gnu11", "-Wall", "-Wno-unused-function", "-Wno-unused-variable"]
        if source.name == "openal.c":
            flags.append("-I" + str(NATIVE / "build/src/openal-soft/include"))
        if source.name == "hlsl_vkd3d.c":
            flags.append("-I" + str(NATIVE / "reference/vkd3d/include"))
        if source.name == "d3d9_dxvk.c":
            flags += ["-I" + str(NATIVE / "dxvk"), "-I" + str(NATIVE / "build/dxvk")]
        if args.rt_check and source.name.startswith("d3d9_"):
            flags.append("-DVOID_RT_CHECK")
        if coverage:
            text, count = coverage.instrument_host(source.read_text(encoding="utf-8"))
            if count:
                source = coverage.write_copy(text, "host", "host", source.name)
                host_copies.add(source)
        tasks.append((source, flags))
    if coverage:
        tasks.append((port.LIFTER / "tools/function_coverage_runtime.c", common + ["-std=gnu11", "-Wall"]))
    mojo_flags = common + ["-w", "-DMOJOSHADER_FLIP_RENDERTARGET", "-DMOJOSHADER_DEPTH_CLIPPING",
        "-DSUPPORT_PROFILE_HLSL=0", "-DSUPPORT_PROFILE_ARB1=0", "-DSUPPORT_PROFILE_ARB1_NV=0",
        "-DSUPPORT_PROFILE_METAL=0", "-DSUPPORT_PROFILE_SPIRV=0", "-DSUPPORT_PROFILE_GLSPIRV=0",
        "-DSUPPORT_PROFILE_GLSL120=0"]
    for name in MOJO_SOURCES:
        tasks.append((port.HOST / "reference/mojoshader" / name, mojo_flags))

    def compile_one(task):
        source, flags = task
        relative = source.relative_to(ROOT)
        obj = out.parent / "obj" / relative.with_suffix(".o")
        obj.parent.mkdir(parents=True, exist_ok=True)
        stamp = obj.with_suffix(".json")
        extra = b""
        if source.name == "openal.c":
            extra = b"".join(header.read_bytes() for header in
                             sorted((NATIVE / "build/src/openal-soft/include").rglob("*.h")))
        if source.name == "hlsl_vkd3d.c":
            extra = b"".join(header.read_bytes() for header in sorted((NATIVE / "reference/vkd3d/include").glob("*.h")))
        if source.name == "d3d9_dxvk.c":
            extra = (NATIVE / "build/dxvk/guest_methods.inc").read_bytes() + (NATIVE / "dxvk/query_wait.inc").read_bytes()
        if source.parent in HOST_DIRS or source in host_copies:
            # Host .inc files are part of the objects that include them (headers are hashed for all).
            text = source.read_bytes()
            for name in sorted(set(re.findall(rb'#include "([A-Za-z0-9_]+\.inc)"', text))):
                included = next((d / name.decode() for d in HOST_DIRS if (d / name.decode()).is_file()), port.HOST / "host" / name.decode())
                if included.is_file():
                    extra += included.read_bytes()
                    if name == b"d3d9_thread.inc":
                        extra += (source.parent / "d3d9_thread_check.inc").read_bytes()
        key = base_digest
        header = generated / source.parent.name / "functions.h"
        if "-DRECOMP_GENERATED_CODE" in flags and source.name != "dispatch.c" and not coverage and header.is_file():
            key = generated_digest + str(header).encode() + header.read_bytes()
        digest = hashlib.sha256(key + source.read_bytes() + json.dumps(flags).encode() + extra).hexdigest()
        if stamp.exists() and obj.exists():
            cached = json.loads(stamp.read_text())
            if cached.get("input") == digest and cached.get("object") == sha(obj):
                return obj, True
        result = subprocess.run([str(clang), *flags, "-c", str(source), "-o", str(obj)],
                                cwd=ROOT, text=True, capture_output=True)
        if result.returncode:
            raise RuntimeError(f"compile failed: {relative}\n{result.stdout}{result.stderr}")
        if result.stderr:
            print(result.stderr.rstrip(), flush=True)
        stamp.write_text(json.dumps({"input": digest, "object": sha(obj)}))
        return obj, False

    objects, cached = [], 0
    with ThreadPoolExecutor(max_workers=args.jobs) as pool:
        futures = [pool.submit(compile_one, task) for task in tasks]
        for index, future in enumerate(as_completed(futures), 1):
            try:
                obj, reused = future.result()
            except BaseException:
                for pending in futures:
                    pending.cancel()
                assert all(pending.running() or pending.done() for pending in futures), "compile failure left queued tasks"
                raise
            objects.append(obj)
            cached += reused
            if index % 25 == 0 or index == len(tasks):
                print(f"compiled {index}/{len(tasks)} ({cached} cached)", flush=True)
    if any(sha(path) != digest for path, digest in pinned.items()):
        raise ValueError("Generated module report, dispatch or PE image changed during compilation")
    response = out.parent / "link.rsp"
    response.write_text("\n".join('"' + p.as_posix() + '"' for p in sorted(objects)))
    subprocess.run([str(clang), "--target=aarch64-linux-android29", "-Wl,-z,max-page-size=16384",
                    *["-Wl,--wrap=" + name for name in WRAPS],
                    *(["-shared", "-Wl,-z,defs"] if args.shared else []),
                    "@" + str(response), "-o", str(out), "-lm", "-ldl", "-llog", "-landroid",
                    str(NATIVE / "build/dxvk/libport_dxvk.a"),
                    str(NATIVE / "build/vkd3d/libvkd3d_shader.a"), "-Wl,--exclude-libs,libvkd3d_shader.a",
                    "-L" + str(runtime["libc++_shared.so"].parent), "-lc++_shared",
                    "-lEGL", "-lGLESv3", "-laaudio", "-lz"], cwd=ROOT, check=True)
    receipt = {"output": str(out), "sha256": sha(out), "compiler": compiler,
               "target": "aarch64-linux-android29", "cflags": common, "generated_cflags": generated_flags,
               "call_protocol": ({"summary": str(args.call_protocol.resolve()), "summary_sha256": sha(args.call_protocol.resolve()),
                                  "transform_sha256": sha(port.LIFTER / "tools/protocol_transform.py"),
                                  "rewritten_sources": protocol_counts[0], "full_bodies": sorted(protocol.full),
                                  "warm_functions": (str(args.warm_functions.resolve()) if args.warm_functions else None),
                                  "warm_sha256": (sha(args.warm_functions.resolve()) if args.warm_functions else None),
                                  "warm_count": len(protocol.warm),
                                  "check": args.protocol_check} if protocol else None),
               "x87_locals": ({"plan": str(args.x87_locals.resolve()), "plan_sha256": sha(args.x87_locals.resolve()),
                               "tool_sha256": sha(port.LIFTER / "tools/x87_locals.py"),
                               "bodies": dict(sorted(x87_plan.stats.items()))} if x87_plan is not None else None),
               "sources": len(tasks), "cached": cached,
               "generated": str(generated), "shared": args.shared,
               "native_dependencies": {path.relative_to(ROOT).as_posix(): digest for path, digest in native_pinned.items()},
               "whole_game": "NOT YET VERIFIED"}
    if coverage:
        receipt["function_coverage"] = {"manifest": str(coverage.manifest_path),
            "identity_sha256": coverage.manifest["identity_sha256"], "entries": len(coverage.manifest["entries"]),
            "tool_sha256": sha(port.LIFTER / "tools/function_coverage.py"),
            "runtime_sha256": sha(port.LIFTER / "tools/function_coverage_runtime.c"),
            "header_sha256": sha(port.LIFTER / "tools/function_coverage_runtime.h")}
    out.with_suffix(".json").write_text(json.dumps(receipt, indent=2) + "\n")
    print(json.dumps(receipt, indent=2))


if __name__ == "__main__":
    main()
