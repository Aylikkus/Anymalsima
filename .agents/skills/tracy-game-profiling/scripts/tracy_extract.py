#!/usr/bin/env python3
"""Export a Tracy capture into CSV text so it can be analysed without the GUI.

Tracy's own `tracy-csvexport` turns a capture into columns of zone events and
plot samples. That is all a coding agent needs for time breakdowns; the GUI is
only required for call stacks, memory and frame images.

The Tracy tool bundle is NOT in this repository. Point at an unpacked official
release (matching the capture's protocol version, currently 0.15.0) with
--tools, $TRACY_TOOLS, or by having `tracy-csvexport` on $PATH. Ask the user
before downloading it; with `--download` this script fetches the release asset
for the current platform.

Outputs into --out (default `<capture>.analysis/`):

    frames.csv      one row per frame set      (`tracy-csvexport -F -S -t 99`)
    zones.csv       per-zone totals            (`tracy-csvexport`)
    events.csv.gz   every zone event and plot  (`tracy-csvexport -u -p`)

Usage:
    tracy_extract.py capture.tracy [--tools DIR] [--out DIR] [--force]
                       [--download] [--parallel-jobs N]
"""

from __future__ import annotations

import argparse
import os
import platform
import shutil
import stat
import subprocess
import sys
import time
import urllib.request
import zipfile
from pathlib import Path

TRACY_VERSION = "0.15.0"
RELEASE_PAGE = f"https://github.com/wolfpld/tracy/releases/tag/v{TRACY_VERSION}"
DOWNLOAD_URL = (
    "https://github.com/wolfpld/tracy/releases/download/v{tag}/{platform}-{tag}.zip"
)
REQUIRED_TOOL = "tracy-csvexport"


def bundle_platform() -> str:
    if sys.platform.startswith("linux"):
        return "linux"
    if sys.platform == "darwin":
        return "macos"
    if sys.platform.startswith("win"):
        return "windows"
    raise SystemExit(f"unsupported platform {sys.platform!r}; unpack the bundle by hand")


def candidate_tools() -> list[Path]:
    """Places a user or a previous run is likely to have left the bundle."""
    roots = []
    if env := os.environ.get("TRACY_TOOLS"):
        roots.append(Path(env))
    roots += [
        Path.cwd() / "tracy-tools",
        Path.cwd() / "build" / "tracy-tools",
        Path.home() / "tracy" / f"{bundle_platform()}-{TRACY_VERSION}",
        Path.home() / ".cache" / "anymalsima" / "tracy-tools",
        Path.home() / "Downloads" / f"{bundle_platform()}-{TRACY_VERSION}",
        Path.home() / "Загрузки" / f"{bundle_platform()}-{TRACY_VERSION}",
        Path("/tmp/opencode/tracy"),
    ]
    return roots


def find_tool(name: str, explicit: str | None) -> Path | None:
    if explicit:
        base = Path(explicit).expanduser()
        for candidate in (base, base / name, base / f"{name}.exe"):
            if candidate.is_file():
                return candidate
        raise SystemExit(f"--tools {explicit!r} does not contain {name}")
    if found := shutil.which(name):
        return Path(found)
    for root in candidate_tools():
        for candidate in (root / name, root / f"{name}.exe"):
            if candidate.is_file():
                return candidate
    return None


def make_executable(path: Path, scratch: Path) -> Path:
    """Tracy binaries often unpack without +x; read-only mounts need a copy."""
    if os.access(path, os.X_OK):
        return path
    try:
        path.chmod(path.stat().st_mode | stat.S_IXUSR | stat.S_IXGRP)
        if os.access(path, os.X_OK):
            return path
    except OSError:
        pass
    scratch.mkdir(parents=True, exist_ok=True)
    copy = scratch / path.name
    shutil.copy2(path, copy)
    copy.chmod(copy.stat().st_mode | stat.S_IXUSR | stat.S_IXGRP)
    return copy


def download_bundle(tools_dir: Path) -> Path:
    """Fetch and unpack the official release asset for this platform."""
    url = DOWNLOAD_URL.format(tag=TRACY_VERSION, platform=bundle_platform())
    print(f"downloading {url}", file=sys.stderr)
    tools_dir.mkdir(parents=True, exist_ok=True)
    archive = tools_dir / f"{bundle_platform()}-{TRACY_VERSION}.zip"
    with urllib.request.urlopen(url) as response, archive.open("wb") as out:
        shutil.copyfileobj(response, out)
    with zipfile.ZipFile(archive) as bundle:
        bundle.extractall(tools_dir)
    archive.unlink(missing_ok=True)
    for entry in tools_dir.iterdir():
        if entry.is_file() and entry.name.startswith("tracy-"):
            try:
                entry.chmod(entry.stat().st_mode | stat.S_IXUSR | stat.S_IXGRP)
            except OSError:
                pass
    print(f"unpacked into {tools_dir}", file=sys.stderr)
    return tools_dir


def run(tool: Path, args: list[str], out_path: Path, label: str) -> None:
    print(f"[{label}] {tool.name} {' '.join(args)}", file=sys.stderr)
    started = time.time()
    with out_path.open("wb") as out:
        proc = subprocess.run([str(tool), *args], stdout=out, stderr=subprocess.PIPE)
    if proc.returncode != 0:
        out_path.unlink(missing_ok=True)
        raise SystemExit(
            f"{label} failed ({proc.returncode}): "
            f"{proc.stderr.decode(errors='replace').strip()}"
        )
    size = out_path.stat().st_size
    human = (f"{size / 1e6:.1f} MB" if size >= 1e6
             else f"{size / 1e3:.0f} kB" if size >= 1e3 else f"{size} B")
    print(f"[{label}] ok, {human} in {time.time() - started:.1f}s",
          file=sys.stderr)


def gzip_file(path: Path) -> Path:
    import gzip

    target = path.with_suffix(path.suffix + ".gz")
    with path.open("rb") as src, gzip.open(target, "wb", compresslevel=1) as dst:
        shutil.copyfileobj(src, dst)
    path.unlink()
    return target


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("capture", type=Path)
    parser.add_argument("--tools", help="directory holding the unpacked Tracy bundle")
    parser.add_argument("--out", type=Path, help="output directory")
    parser.add_argument("--force", action="store_true", help="re-export existing files")
    parser.add_argument("--download", action="store_true",
                        help="download the official bundle (ask the user first)")
    parser.add_argument("--keep-plain", action="store_true",
                        help="keep the uncompressed unwrapped CSV")
    args = parser.parse_args()

    if not args.capture.is_file():
        raise SystemExit(f"no such capture: {args.capture}")

    out = args.out or args.capture.with_suffix(".analysis")
    out.mkdir(parents=True, exist_ok=True)
    tools = args.tools
    tool = find_tool(REQUIRED_TOOL, tools)
    if tool is None:
        if not args.download:
            raise SystemExit(
                f"{REQUIRED_TOOL} not found.\n"
                f"Get the {TRACY_VERSION} bundle (it must match the capture's "
                f"protocol version) from {RELEASE_PAGE}\n"
                f"(assets: linux-{TRACY_VERSION}.zip, macos-{TRACY_VERSION}.zip, "
                f"windows-{TRACY_VERSION}.zip, plus tracy.pdf), unpack it, then "
                f"pass --tools <dir> or set TRACY_TOOLS.\n"
                f"Ask the user before passing --download."
            )
        tools = str(download_bundle(out / "tools"))
        tool = find_tool(REQUIRED_TOOL, tools)
        if tool is None:
            raise SystemExit("downloaded bundle does not contain " + REQUIRED_TOOL)
    tool = make_executable(tool, out / "tools")

    version = subprocess.run([str(tool), "--version"], capture_output=True, text=True)
    banner = (version.stdout or version.stderr).strip().splitlines()
    if banner:
        print(f"using {banner[0]}", file=sys.stderr)
        if TRACY_VERSION not in banner[0]:
            print(
                f"warning: capture and tools should use the same protocol; "
                f"expected {TRACY_VERSION}",
                file=sys.stderr,
            )

    frames = out / "frames.csv"
    zones = out / "zones.csv"
    events = out / "events.csv.gz"

    if args.force or not frames.exists():
        run(tool, ["-F", "-S", "-t", "99", str(args.capture)], frames, "frames")
    if args.force or not zones.exists():
        run(tool, [str(args.capture)], zones, "zones")
    if args.force or not events.exists():
        plain = out / "events.csv"
        run(tool, ["-u", "-p", str(args.capture)], plain, "events")
        if args.keep_plain:
            print(f"[events] left uncompressed at {plain}", file=sys.stderr)
        else:
            events = gzip_file(plain)

    print(f"\nextracted into {out}", file=sys.stderr)
    print(f"  {zones.name}        per-zone totals", file=sys.stderr)
    print(f"  {frames.name}       per-frame-set statistics", file=sys.stderr)
    print(f"  {events.name}  every event and plot", file=sys.stderr)
    print(f"\nnext: {Path(__file__).name.replace('extract', 'report')} "
          f"{out} summary", file=sys.stderr)
    return 0


if __name__ == "__main__":
    sys.exit(main())
