#!/bin/sh
set -eu
runner="${1:?usage: emulator_cli_test.sh vkport}"
if error="$("$runner" run examples/button_callbacks.vk --emulate 2>&1)"; then
    echo "A non-SDL build accepted --emulate." >&2
    exit 1
fi
expected="This build does not include the SDL3 UI emulator."
if [ "$error" != "$expected" ]; then
    printf 'Unexpected emulator error: %s\n' "$error" >&2
    exit 1
fi
output="$("$runner" run examples/hello.vk --emulate)"
expected_output="$(printf 'Hello from Vektkove\n5')"
if [ "$output" != "$expected_output" ]; then
    printf 'Non-UI --emulate output changed: %s\n' "$output" >&2
    exit 1
fi
echo "SDL emulator availability error test passed"
