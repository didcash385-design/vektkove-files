#!/bin/sh
set -eu

app=$1
temp=$(mktemp -d "${TMPDIR:-/tmp}/vektkove-editions.XXXXXX")
cleanup() {
    rm -f "$temp/Contents/MacOS/Vektkove" "$temp/Contents/MacOS/vk" \
        "$temp/Contents/Frameworks/libSDL3.0.dylib" "$temp/program with spaces.vk" \
        "$temp/invalid.vk" "$temp/error.txt"
    rmdir "$temp/Contents/MacOS" "$temp/Contents/Frameworks" "$temp/Contents" "$temp"
}
trap cleanup EXIT
mkdir -p "$temp/Contents/MacOS" "$temp/Contents/Frameworks"
cp "$app/MacOS/Vektkove" "$app/MacOS/vk" "$temp/Contents/MacOS/"
cp "$app/Frameworks/libSDL3.0.dylib" "$temp/Contents/Frameworks/"
printf 'out "relocated"\nhalt\n' > "$temp/program with spaces.vk"
result=$("$temp/Contents/MacOS/Vektkove" --run "$temp/program with spaces.vk")
[ "$result" = "relocated" ]
printf 'invalid\n' > "$temp/invalid.vk"
if "$temp/Contents/MacOS/Vektkove" --run "$temp/invalid.vk" > "$temp/error.txt" 2>&1; then
    echo "Invalid program unexpectedly succeeded." >&2
    exit 1
fi
grep -q 'Unknown command' "$temp/error.txt"
if "$temp/Contents/MacOS/Vektkove" --run "$temp/missing.vk" > "$temp/error.txt" 2>&1; then
    echo "Missing program unexpectedly succeeded." >&2
    exit 1
fi
grep -q 'Could not open' "$temp/error.txt"
echo "C++ macOS app runner tests passed"
