"""Downloads the upstream sources and host tools the native builds need (dependencies-sources.json) into
build/src and build/host-tools. Idempotent: what is already there at the pinned commit or hash is kept.

usage: python tools/fetch_sources.py [--only NAME ...]
"""
import argparse
import hashlib
import io
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tarfile
import urllib.request
import zipfile

ROOT = Path(__file__).resolve().parents[1]
SRC = ROOT / "build/src"
TOOLS = ROOT / "build/host-tools"
PINS = json.loads((ROOT / "dependencies-sources.json").read_text(encoding="utf-8"))


def git(*args, cwd):
    subprocess.run(["git", "-c", "core.autocrlf=false", "-c", "core.symlinks=false", *args], cwd=cwd, check=True)


def remove_tree(path):
    """shutil.rmtree that also removes read-only files (git's packs on Windows)."""
    import stat

    def writable(function, name, _):
        os.chmod(name, stat.S_IWRITE)
        function(name)
    shutil.rmtree(path, onerror=writable)


def head(path):
    if not Path(path).is_dir():   # not fetched yet (a fresh checkout)
        return None
    result = subprocess.run(["git", "rev-parse", "HEAD"], cwd=path, capture_output=True, text=True)
    return result.stdout.strip() if result.returncode == 0 else None


def resolve_symlinks(tree):
    """Without symlink support git writes a link as a small file holding its target; copy the target instead."""
    listed = subprocess.run(["git", "ls-files", "-s"], cwd=tree, capture_output=True, text=True, check=True).stdout
    links = [line.split("\t", 1)[1] for line in listed.splitlines() if line.startswith("120000 ")]
    for _ in range(3):   # links to links
        for relative in links:
            path = tree / relative
            if path.is_dir() or not path.is_file() or path.stat().st_size > 512:
                continue
            target = (path.parent / path.read_text(encoding="utf-8").strip()).resolve()
            if target.is_dir():
                path.unlink()
                shutil.copytree(target, path)
            elif target.is_file():
                shutil.copyfile(target, path)


def fetch_git(name, pin):
    tree = SRC / name
    if head(tree) == pin["commit"]:
        return
    if tree.exists():
        remove_tree(tree)
    tree.mkdir(parents=True)
    git("init", "-q", cwd=tree)
    print(f"fetching {name} {pin['commit'][:12]}", flush=True)
    git("fetch", "-q", "--depth", "1", pin["url"], pin["commit"], cwd=tree)
    git("checkout", "-q", "FETCH_HEAD", cwd=tree)
    if pin.get("submodules"):
        git("submodule", "update", "-q", "--init", "--depth", "1", cwd=tree)
    if head(tree) != pin["commit"]:
        raise SystemExit(f"{name}: checked out {head(tree)}, expected {pin['commit']}")
    resolve_symlinks(tree)


def download(url, sha256):
    print(f"downloading {url}", flush=True)
    with urllib.request.urlopen(url, timeout=120) as response:
        data = response.read()
    if hashlib.sha256(data).hexdigest() != sha256:
        raise SystemExit(f"SHA-256 mismatch for {url}")
    return data


def fetch_archive(name, pin):
    tree = SRC / name
    stamp = tree / ".fetched-sha256"
    if stamp.is_file() and stamp.read_text().strip() == pin["sha256"]:
        return
    data = download(pin["url"], pin["sha256"])
    if tree.exists():
        remove_tree(tree)
    tree.mkdir(parents=True)
    strip = pin.get("strip", 0)
    with tarfile.open(fileobj=io.BytesIO(data), mode="r:gz") as archive:
        for member in archive.getmembers():
            parts = Path(member.name).parts[strip:]
            if not parts or member.issym() or member.islnk():
                continue
            member.name = str(Path(*parts))
            if member.name.startswith(("/", "..")) or ".." in Path(member.name).parts:
                raise SystemExit(f"{name}: unsafe path in archive: {member.name}")
            archive.extract(member, tree)
    stamp.write_text(pin["sha256"] + "\n")


def fetch_host_tools():
    tools = PINS["host_tools"]
    python = TOOLS / "python"
    stamp = python / ".packages"
    wanted = "\n".join(tools["python_packages"]) + "\n"
    if not (stamp.is_file() and stamp.read_text() == wanted):
        subprocess.run([sys.executable, "-m", "pip", "install", "-q", "--upgrade", "--target", str(python),
                        *tools["python_packages"]], check=True)
        stamp.write_text(wanted)
    flex = TOOLS / "winflexbison"
    if os.name == "nt" and not (flex / "bison.exe").is_file():
        pin = tools["win_flex_bison"]
        data = download(pin["url"], pin["sha256"])
        flex.mkdir(parents=True, exist_ok=True)
        zipfile.ZipFile(io.BytesIO(data)).extractall(flex)
        # meson finds flex and bison by these names too
        shutil.copyfile(flex / "win_flex.exe", flex / "flex.exe")
        shutil.copyfile(flex / "win_bison.exe", flex / "bison.exe")
    glslang = TOOLS / "glslang/bin"
    exe = "glslangValidator.exe" if os.name == "nt" else "glslangValidator"
    if not (glslang / exe).is_file():
        found = shutil.which("glslangValidator")
        if not found and os.environ.get("VULKAN_SDK"):
            candidate = Path(os.environ["VULKAN_SDK"]) / ("Bin" if os.name == "nt" else "bin") / exe
            found = str(candidate) if candidate.is_file() else None
        if not found:
            raise SystemExit("glslangValidator not found: install the Vulkan SDK (VULKAN_SDK) or put it on PATH")
        glslang.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(found, glslang / exe)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--only", action="append", help="mesa, dxvk, openal-soft, oboe or host-tools")
    args = parser.parse_args()
    wanted = set(args.only or [*PINS["git"], *PINS["archives"], "host-tools"])
    for name, pin in PINS["git"].items():
        if name in wanted:
            fetch_git(name, pin)
    for name, pin in PINS["archives"].items():
        if name in wanted:
            fetch_archive(name, pin)
    if "host-tools" in wanted:
        fetch_host_tools()


if __name__ == "__main__":
    main()
