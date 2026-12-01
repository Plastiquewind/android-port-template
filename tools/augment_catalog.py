"""Adds vtable slot targets to an existing disasm32 catalog without a full rerun.

disasm32.py has no incremental mode: a run on a large game executable takes about an hour. This script loads its
catalog, keeps only the vtable_scan slot targets that look like real function starts, decodes those (and
whatever they call that the catalog lacks) with pcrecomp's own Disassembler, adds them as starts, and clamps
every extent to the next start the way disasm32 does.

A slot target counts as a start when it is not inside an instruction of the body that contains it and the
byte before it ends something: int3 or nop padding, or a ret / ret imm16. Most of a large executable's missing slots
fail this (5,697 of 6,285 land mid-instruction: data such as UTF-16 text read as pointers).

usage: python tools/augment_catalog.py EXE functions.json vtables.json -o functions_aug.json
"""
import argparse
import bisect
import json
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
TOOLS = os.path.join(HERE, "..", "reference", "pcrecomp", "tools")
sys.path.insert(0, os.path.join(TOOLS, "disasm"))
sys.path.insert(0, os.path.join(TOOLS, "pe"))
from disasm32 import Disassembler, _func_to_dict, clamp_extents  # noqa: E402
from pe_analyze import analyze_pe, build_iat_map  # noqa: E402
from capstone import Cs, CS_ARCH_X86, CS_MODE_32  # noqa: E402


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("exe")
    ap.add_argument("functions")
    ap.add_argument("vtables")
    ap.add_argument("-o", "--output", required=True)
    args = ap.parse_args()

    info = analyze_pe(args.exe)
    iat = build_iat_map(info)
    pe_data = open(args.exe, "rb").read()
    dis = Disassembler(pe_data, info.image_base, info.sections)
    catalog = json.load(open(args.functions))
    funcs = {f["address"]: f for f in catalog["functions"]}
    starts = sorted(a for a, f in funcs.items() if f["entry_kind"] == "start")
    ends = {a: funcs[a]["end"] for a in starts}

    md = Cs(CS_ARCH_X86, CS_MODE_32)
    boundary_cache = {}

    def boundaries(start):
        if start not in boundary_cache:
            size = min(ends[start] - start, 0x40000)
            data = dis.read_bytes(start, size) or b""
            boundary_cache[start] = {i.address for i in md.disasm(data, start)}
        return boundary_cache[start]

    def ends_something(va):
        before = dis.read_bytes(va - 3, 3)
        return bool(before) and (before[2] in (0xCC, 0x90, 0xC3) or before[0] == 0xC2)

    slots = set()
    for table in json.load(open(args.vtables)):
        for entry in table["entries"]:
            slots.add(int(entry, 16))
    missing = sorted(a for a in slots if a not in funcs and dis.is_code_address(a))
    seeds, rejected_mid, rejected_weak = [], 0, 0
    for va in missing:
        i = bisect.bisect_right(starts, va) - 1
        inside = i >= 0 and starts[i] <= va < ends[starts[i]]
        if inside and va not in boundaries(starts[i]):
            rejected_mid += 1
            continue
        if not ends_something(va):
            rejected_weak += 1
            continue
        seeds.append(va)
    print(f"[*] {len(missing)} slot targets missing from the catalog: {len(seeds)} seeds, "
          f"{rejected_mid} mid-instruction, {rejected_weak} not after padding or a ret")

    added = {}
    work = list(seeds)
    while work:
        va = work.pop()
        if va in funcs or va in added:
            continue
        func = dis.disassemble_function(va, iat)
        if func is None:
            continue
        added[va] = func
        for target in func.calls_to:
            if target not in funcs and target not in added:
                work.append(target)
    print(f"[*] decoded {len(added)} new functions ({len(added) - len(seeds)} reached only by their calls)")

    for va, func in added.items():
        funcs[va] = _func_to_dict(func)
    sizes = {a: f["size"] for a, f in funcs.items()}
    all_starts = [a for a, f in funcs.items() if f["entry_kind"] == "start"]
    clamped = clamp_extents(sizes, info.code_end, starts=all_starts)
    for a, size in sizes.items():
        if size != funcs[a]["size"]:
            funcs[a]["size"] = size
            funcs[a]["end"] = a + size
    print(f"[*] clamped {clamped} extents")

    out_funcs = [funcs[a] for a in sorted(funcs)]
    catalog["functions"] = out_funcs
    catalog["stats"]["functions"] = len(out_funcs)
    catalog["stats"]["augmented_from_vtables"] = len(added)
    with open(args.output, "w") as f:
        json.dump(catalog, f, indent=1)
    print(f"[*] wrote {args.output}: {len(out_funcs)} entries")


if __name__ == "__main__":
    main()
