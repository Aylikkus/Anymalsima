#!/usr/bin/env bash
# Build the Gate I performance harness against the frozen Gate A tree.
# Run from the repository root. The first argument is the frozen root created
# by build_feature_reference.sh (default: build/gate-a-newref).
set -euo pipefail
frozen="${1:-build/gate-a-newref}"
repo="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
source_tree="$repo/$frozen/src"
build_tree="$repo/$frozen/ref"
if [[ ! -f "$source_tree/tests/integration/feature_export.cpp" ||
      ! -f "$build_tree/tests/libworld_logic_cpu.a" ]]; then
    echo "Missing frozen reference tree or built library under $frozen" >&2
    exit 1
fi
python3 - "$repo" "$source_tree" "$build_tree" <<'PY'
import shlex
import subprocess
import sys
from pathlib import Path

repo = Path(sys.argv[1])
source_tree = Path(sys.argv[2])
build_tree = Path(sys.argv[3])
object_file = build_tree / "tests/feature_performance_ref.o"
binary = build_tree / "tests/feature_performance_ref"
python = shlex.quote(sys.executable)
commands = subprocess.check_output(
    ["ninja", "-C", str(build_tree), "-t", "commands", "feature_export"],
    text=True,
).splitlines()
compile_line = next(
    line
    for line in commands
    if line.startswith("/usr/bin/clang++")
    and "feature_export.cpp" in line
    and " -c " in line
)
tokens = shlex.split(compile_line)
compile_args = [tokens[0]]
index = 1
while index < len(tokens):
    token = tokens[index]
    if token in ("-MD", "-MT", "-MF", "-o"):
        index += 2
        continue
    if (
        token.startswith("@")
        or "CMakeFiles/feature_export" in token
        or token.startswith("-DANYM_FEATURE_EXPORT")
        or token.endswith("feature_export.cpp")
    ):
        index += 1
        continue
    compile_args.append(token)
    index += 1
compile_args += [
    "-o",
    str(object_file),
    "-c",
    f'-DASSET_ROOT="{source_tree}"',
    f'-DSOIL_CONTENT_DIR="{source_tree}/assets/data"',
    str(repo / "tests/benchmarks/feature_performance.cpp"),
]
subprocess.check_call(compile_args)

link_line = next(
    line
    for line in commands
    if line.strip().startswith(": &&")
    and "/usr/bin/clang++" in line
    and "tests/feature_export" in line
)
tokens = [token for token in shlex.split(link_line) if token not in (":", "&&")]
link_args = []
index = 0
while index < len(tokens):
    token = tokens[index]
    if token == "-o":
        link_args += ["-o", str(binary)]
        index += 2
        continue
    if token == "-Xlinker" and index + 1 < len(tokens) and tokens[index + 1].startswith(
        "--dependency-file"
    ):
        index += 2
        continue
    if token.startswith("--dependency-file") or token.startswith("@") or token.endswith(".o"):
        index += 1
        continue
    link_args.append(token)
    index += 1
link_args.insert(1, str(object_file))
subprocess.check_call(link_args, cwd=build_tree)
print(binary)
PY
