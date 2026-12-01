#!/bin/sh
set -eu
cd "$(dirname "$0")/.."
NATIVE="${1:-./vk}"
PORTABLE="${2:-./vkport}"
WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT HUP INT TERM
mkdir -p "$WORK/modules"

case "$(uname -s)" in
    Darwin) clang -dynamiclib -Ithird_party/cjson -Iportable portable/native_test_plugin.c third_party/cjson/cJSON.c -o "$WORK/modules/native_test_plugin.dylib" ;;
    Linux) cc -shared -fPIC -Ithird_party/cjson -Iportable portable/native_test_plugin.c third_party/cjson/cJSON.c -o "$WORK/modules/native_test_plugin.so" ;;
    *) echo "Native ABI fixture is unsupported on this test host." >&2; exit 1 ;;
esac
LIBRARY="$(basename "$WORK"/modules/native_test_plugin.*)"
cat > "$WORK/modules/native.vk" <<EOF
import native math "./$LIBRARY"
set left 4
set right 5
native_call total math sum \$left \$right
list values
list_append values 7
native_call echoed_list math echo \$values
native_call echoed_text math echo "hello native"
out \$total
out \$echoed_list
out \$echoed_text
EOF
cat > "$WORK/main.vk" <<'EOF'
import "modules/native.vk"
EOF

printf '9\n[7]\nhello native\n' > "$WORK/expected.out"
"$NATIVE" run "$WORK/main.vk" > "$WORK/native.out"
"$PORTABLE" run "$WORK/main.vk" > "$WORK/portable.out"
cmp "$WORK/expected.out" "$WORK/native.out"
cmp "$WORK/expected.out" "$WORK/portable.out"
"$NATIVE" compile "$WORK/main.vk" "$WORK/native.vkb"
"$PORTABLE" run "$WORK/native.vkb" > "$WORK/bytecode.out"
cmp "$WORK/expected.out" "$WORK/bytecode.out"

cat > "$WORK/failure.vk" <<EOF
import native math "$WORK/modules/$LIBRARY"
native_call result math fail
EOF
for runner in "$NATIVE" "$PORTABLE"; do
    if "$runner" run "$WORK/failure.vk" > /dev/null 2> "$WORK/failure.err"; then
        echo "native ABI failure was reported as success" >&2
        exit 1
    fi
    grep -F 'fixture requested failure' "$WORK/failure.err" >/dev/null
done
cat > "$WORK/invalid-result.vk" <<EOF
import native math "$WORK/modules/$LIBRARY"
native_call result math bad_json
EOF
for runner in "$NATIVE" "$PORTABLE"; do
    if "$runner" run "$WORK/invalid-result.vk" > /dev/null 2> "$WORK/invalid-result.err"; then
        echo "invalid native JSON result was accepted" >&2
        exit 1
    fi
    grep -F 'invalid or unsupported JSON' "$WORK/invalid-result.err" >/dev/null
done
echo "Native JSON ABI tests passed"
