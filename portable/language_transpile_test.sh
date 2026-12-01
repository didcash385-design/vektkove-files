#!/bin/sh
set -eu
cd "$(dirname "$0")/.."
NATIVE="${1:-./vk}"
PORTABLE="${2:-./vkport}"
WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT HUP INT TERM

cat > "$WORK/example.c" <<'EOF'
#include <stdio.h>
int main() {
    int total = 4;
    for (int i = 0; i < 3; i++) {
        total = total + i;
    }
    if (total == 7) {
        printf("%d\n", total);
    }
    return 0;
}
EOF
cat > "$WORK/example.cpp" <<'EOF'
#include <iostream>
int main() {
    int total = 7;
    std::cout << total << std::endl;
}
EOF
cat > "$WORK/example.java" <<'EOF'
public class Example {
    public static void main(String[] args) {
        int total = 7;
        System.out.println(total);
    }
}
EOF
cat > "$WORK/example.lua" <<'EOF'
local total = 4
for i = 1, 2 do
    total = total + i
end
print(total)
EOF
printf '7\n' > "$WORK/expected.out"

for language in c cpp java lua; do
    "$NATIVE" "transpile-$language" "$WORK/example.$language" "$WORK/native-$language.vk"
    "$PORTABLE" "transpile-$language" "$WORK/example.$language" "$WORK/portable-$language.vk"
    cmp "$WORK/native-$language.vk" "$WORK/portable-$language.vk"
    "$NATIVE" run "$WORK/native-$language.vk" > "$WORK/native-$language.out"
    "$PORTABLE" run "$WORK/portable-$language.vk" > "$WORK/portable-$language.out"
    cmp "$WORK/expected.out" "$WORK/native-$language.out"
    cmp "$WORK/expected.out" "$WORK/portable-$language.out"
done

printf 'int main() {\n    std::vector<int> items;\n}\n' > "$WORK/unsupported.cpp"
if "$NATIVE" transpile-cpp "$WORK/unsupported.cpp" > /dev/null 2>&1; then
    echo "C++ translator accepted unsupported syntax" >&2
    exit 1
fi
if "$PORTABLE" transpile-cpp "$WORK/unsupported.cpp" > /dev/null 2>&1; then
    echo "portable C++ translator accepted unsupported syntax" >&2
    exit 1
fi
echo "C/C++/Java/Lua subset translator tests passed"
