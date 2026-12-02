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
    assert {"program.vkb", "python_runtime.py", "run.sh", "README.txt"} <= names
    assert len(names & {"vk", "vkport"}) == 1
    assert archive.testzip() is None
    runtime = archive.getinfo(next(iter(names & {"vk", "vkport"})))
    assert runtime.external_attr >> 16 & 0o111
    archive.extractall(sys.argv[2])
PY
    chmod +x "$WORK/unpacked/run.sh"
    if [ -f "$WORK/unpacked/vk" ]; then
        chmod +x "$WORK/unpacked/vk"
        PACKAGE_RUNTIME=vk
    else
        chmod +x "$WORK/unpacked/vkport"
        PACKAGE_RUNTIME=vkport
    fi
    "$WORK/unpacked/run.sh" > "$WORK/output.out"
    cmp "$WORK/expected.out" "$WORK/output.out"
    printf "print('python package works')\n" > "$WORK/python.py"
    (cd "$WORK" && "./unpacked/$PACKAGE_RUNTIME" run-python "$WORK/python.py") > "$WORK/python.out"
    printf 'python package works\n' > "$WORK/python.expected"
    cmp "$WORK/python.expected" "$WORK/python.out"
    "$runner" compile "$WORK/package.vk" "$WORK/program.vkb"
    "$runner" package "$WORK/program.vkb" "$WORK/bytecode.zip"
    printf 'protected helper contents\n' > "$WORK/protected.zip"
    if VEKTKOVE_PYTHON_HELPER="$WORK/protected.zip" "$runner" package "$WORK/package.vk" "$WORK/protected.zip" 2>/dev/null; then
        echo "package command replaced its Python helper" >&2
        exit 1
    fi
    printf 'protected helper contents\n' > "$WORK/protected.expected"
    cmp "$WORK/protected.expected" "$WORK/protected.zip"
    if "$runner" package "$WORK/package.vk" "$WORK/invalid.tar" 2>/dev/null; then
        echo "package command accepted a non-ZIP output path" >&2
        exit 1
    fi
done
echo "Package creation tests passed"
