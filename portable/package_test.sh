#!/bin/sh
set -eu
cd "$(dirname "$0")/.."
NATIVE="${1:-./vk}"
PORTABLE="${2:-./vkport}"
WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT HUP INT TERM
cat > "$WORK/package.vk" <<'EOF'
text greeting "package works"
out $greeting
EOF
printf 'package works\n' > "$WORK/expected.out"

for runner in "$NATIVE" "$PORTABLE"; do
    "$runner" package "$WORK/package.vk" "$WORK/program.zip"
    python3 - "$WORK/program.zip" "$WORK/unpacked" <<'PY'
import sys
import shutil
import zipfile

shutil.rmtree(sys.argv[2], ignore_errors=True)
with zipfile.ZipFile(sys.argv[1]) as archive:
    names = set(archive.namelist())
    assert {"program.vkb", "run.sh", "README.txt"} <= names
    assert len(names & {"vk", "vkport"}) == 1
    assert archive.testzip() is None
    runtime = archive.getinfo(next(iter(names & {"vk", "vkport"})))
    assert runtime.external_attr >> 16 & 0o111
    archive.extractall(sys.argv[2])
PY
    chmod +x "$WORK/unpacked/run.sh"
    if [ -f "$WORK/unpacked/vk" ]; then
        chmod +x "$WORK/unpacked/vk"
    else
        chmod +x "$WORK/unpacked/vkport"
    fi
    "$WORK/unpacked/run.sh" > "$WORK/output.out"
    cmp "$WORK/expected.out" "$WORK/output.out"
    "$runner" compile "$WORK/package.vk" "$WORK/program.vkb"
    "$runner" package "$WORK/program.vkb" "$WORK/bytecode.zip"
    if "$runner" package "$WORK/package.vk" "$WORK/invalid.tar" 2>/dev/null; then
        echo "package command accepted a non-ZIP output path" >&2
        exit 1
    fi
done
echo "Package creation tests passed"
