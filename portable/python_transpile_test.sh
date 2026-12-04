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
printf '120\n3\n90\n3\nstep total\n3\n2\n1\n0\n8\nv2\n' > "$WORK/expected.out"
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
printf 'for value in values:\n    print(value)\n' > "$WORK/unsupported-loop.py"
if "$NATIVE" transpile-python "$WORK/unsupported-loop.py" > /dev/null 2> "$WORK/native-loop.err"; then
    echo "native transpiler accepted unsupported for-loop syntax" >&2
    exit 1
fi
if "$PORTABLE" transpile-python "$WORK/unsupported-loop.py" > /dev/null 2> "$WORK/portable-loop.err"; then
    echo "portable transpiler accepted unsupported for-loop syntax" >&2
    exit 1
fi
grep -F 'Line 1: for loops require' "$WORK/native-loop.err" >/dev/null
grep -F 'Line 1: for loops require' "$WORK/portable-loop.err" >/dev/null
cat > "$WORK/range.py" <<'PY'
for value in range(5):
    if value == 1:
        continue
    if value == 4:
        break
    print(value)
for value in range(2, 5):
    print(value)
step = 2
for value in range(0, 7, step):
    print(value)
for value in range(5, 0, -2):
    print(value)
PY
"$NATIVE" transpile-python "$WORK/range.py" "$WORK/range-native.vk"
"$PORTABLE" transpile-python "$WORK/range.py" "$WORK/range-portable.vk"
cmp "$WORK/range-native.vk" "$WORK/range-portable.vk"
"$NATIVE" run "$WORK/range-native.vk" > "$WORK/range-native.out"
"$PORTABLE" run "$WORK/range-native.vk" > "$WORK/range-portable.out"
cmp "$WORK/range-native.out" "$WORK/range-portable.out"
printf '0\n2\n3\n2\n3\n4\n0\n2\n4\n6\n5\n3\n1\n' > "$WORK/range-expected.out"
cmp "$WORK/range-expected.out" "$WORK/range-native.out"
printf 'step = 0\nfor value in range(1, 2, step):\n    print(value)\n' > "$WORK/zero-step.py"
"$NATIVE" transpile-python "$WORK/zero-step.py" "$WORK/zero-step.vk"
if "$NATIVE" run "$WORK/zero-step.vk" > /dev/null 2> "$WORK/native-zero-step.err"; then
    echo "native runner accepted a zero range step" >&2
    exit 1
fi
if "$PORTABLE" run "$WORK/zero-step.vk" > /dev/null 2> "$WORK/portable-zero-step.err"; then
    echo "portable runner accepted a zero range step" >&2
    exit 1
fi
grep -F 'range() arg 3 must not be zero' "$WORK/native-zero-step.err" >/dev/null
grep -F 'range() arg 3 must not be zero' "$WORK/portable-zero-step.err" >/dev/null
echo "Python subset transpiler tests passed"
