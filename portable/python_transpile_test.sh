#!/bin/sh
set -eu
cd "$(dirname "$0")/.."
NATIVE="${1:-./vk}"
PORTABLE="${2:-./vkport}"
WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT HUP INT TERM

"$NATIVE" transpile-python examples/python_subset.py "$WORK/native.vk"
"$PORTABLE" transpile-python examples/python_subset.py "$WORK/portable.vk"
cmp "$WORK/native.vk" "$WORK/portable.vk"
"$NATIVE" run "$WORK/native.vk" > "$WORK/native.out"
"$PORTABLE" run "$WORK/native.vk" > "$WORK/portable.out"
cmp "$WORK/native.out" "$WORK/portable.out"
printf '120\n3\n90\n3\n' > "$WORK/expected.out"
cmp "$WORK/expected.out" "$WORK/native.out"
"$NATIVE" transpile-python examples/python_subset.py > "$WORK/stdout.vk"
cmp "$WORK/native.vk" "$WORK/stdout.vk"
"$PORTABLE" transpile-python examples/python_subset.py > "$WORK/portable-stdout.vk"
cmp "$WORK/native.vk" "$WORK/portable-stdout.vk"

printf 'import os\n' > "$WORK/unsupported.py"
if "$NATIVE" transpile-python "$WORK/unsupported.py" > /dev/null 2> "$WORK/native.err"; then
    echo "native transpiler accepted unsupported syntax" >&2
    exit 1
fi
if "$PORTABLE" transpile-python "$WORK/unsupported.py" > /dev/null 2> "$WORK/portable.err"; then
    echo "portable transpiler accepted unsupported syntax" >&2
    exit 1
fi
grep -F 'Line 1: unsupported Python syntax: import os' "$WORK/native.err" >/dev/null
grep -F 'Line 1: unsupported Python syntax: import os' "$WORK/portable.err" >/dev/null
printf 'for value in range(3):\n    print(value)\n' > "$WORK/unsupported-loop.py"
if "$NATIVE" transpile-python "$WORK/unsupported-loop.py" > /dev/null 2> "$WORK/native-loop.err"; then
    echo "native transpiler accepted unsupported for-loop syntax" >&2
    exit 1
fi
if "$PORTABLE" transpile-python "$WORK/unsupported-loop.py" > /dev/null 2> "$WORK/portable-loop.err"; then
    echo "portable transpiler accepted unsupported for-loop syntax" >&2
    exit 1
fi
grep -F 'Line 1: unsupported Python syntax: for value in range(3):' "$WORK/native-loop.err" >/dev/null
grep -F 'Line 1: unsupported Python syntax: for value in range(3):' "$WORK/portable-loop.err" >/dev/null
echo "Python subset transpiler tests passed"
