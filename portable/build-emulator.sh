#!/bin/sh
set -eu
cd "$(dirname "$0")/.."

target="${1:-}"
SDL3_PREFIX="${SDL3_PREFIX:-}"
ZIG="${ZIG:-zig}"
if [ -z "$target" ] || [ -z "$SDL3_PREFIX" ]; then
    echo "Usage: SDL3_PREFIX=/target/SDL3 ZIG=/path/to/zig $0 linux-x64|linux-aarch64|windows-x64|windows-arm64" >&2
    exit 1
fi
[ -f "$SDL3_PREFIX/include/SDL3/SDL.h" ] || {
    echo "SDL3 headers not found under $SDL3_PREFIX/include." >&2
    exit 1
}

case "$target" in
    linux-x64)
        sodium_target=linux-x64-gnu
        output=vk
        runtime="$SDL3_PREFIX/lib/libSDL3.so"
        ;;
    linux-aarch64)
        sodium_target=linux-aarch64-gnu
        output=vk
        runtime="$SDL3_PREFIX/lib/libSDL3.so"
        ;;
    windows-x64)
        command -v "$ZIG" >/dev/null 2>&1 || [ -x "$ZIG" ] || {
            echo "Zig compiler not found. Set ZIG=/path/to/zig." >&2
            exit 1
        }
        zig_target=x86_64-windows-gnu
        sodium_target=windows-x64
        output=vk.exe
        runtime="$SDL3_PREFIX/bin/SDL3.dll"
        ;;
    windows-arm64)
        command -v "$ZIG" >/dev/null 2>&1 || [ -x "$ZIG" ] || {
            echo "Zig compiler not found. Set ZIG=/path/to/zig." >&2
            exit 1
        }
        zig_target=aarch64-windows-gnu
        sodium_target=windows-arm64
        output=vk.exe
        runtime="$SDL3_PREFIX/bin/SDL3.dll"
        ;;
    *)
        echo "Unsupported emulator target: $target" >&2
        exit 1
        ;;
esac

portable/build-sodium.sh "$sodium_target" >/dev/null
mkdir -p "dist/emulator/$target"
out="$PWD/dist/emulator/$target"

if [ "$target" = linux-x64 ] || [ "$target" = linux-aarch64 ]; then
    sdl_library=-lSDL3
elif [ "$target" = windows-x64 ] && [ -f "$SDL3_PREFIX/lib/libSDL3.dll.a" ]; then
    sdl_library="$SDL3_PREFIX/lib/libSDL3.dll.a"
elif [ "$target" = windows-arm64 ] && [ -f "$SDL3_PREFIX/lib/SDL3.lib" ]; then
    sdl_library="$SDL3_PREFIX/lib/SDL3.lib"
elif [ "$target" = windows-x64 ] && [ -f "$SDL3_PREFIX/lib/SDL3.lib" ]; then
    sdl_library="$SDL3_PREFIX/lib/SDL3.lib"
else
    sdl_library="-lSDL3"
fi

if [ ! -f "$runtime" ]; then
    echo "SDL3 runtime library not found: $runtime" >&2
    exit 1
fi

case "$target" in
    linux-*)
        "${CXX:-c++}" -std=c++17 -static-libstdc++ -static-libgcc -O2 -Wall -Wextra -Wno-missing-field-initializers -Wno-missing-braces -Werror \
            -DVK_USE_SDL3 -DCJSON_HIDE_SYMBOLS -DSODIUM_STATIC \
            -Ideps/sodium-"$sodium_target"/include -I"$SDL3_PREFIX/include" \
            portable/vkport.cpp portable/vkruntime.cpp portable/vkai.cpp portable/vkjson.cpp portable/vkpy.cpp \
            portable/vklang.cpp portable/vkcrypto.cpp portable/vknative.cpp portable/vkmodules.cpp portable/vkblocks.cpp portable/vkcompiler.cpp portable/vkcore.cpp portable/vknumeric.cpp portable/vkclock.cpp portable/vkfile.cpp \
            portable/vkpackage.cpp portable/vkpython.cpp portable/vkemulator.cpp \
            deps/sodium-"$sodium_target"/lib/libsodium.a "$sdl_library" \
            -L"$SDL3_PREFIX/lib" -Wl,-rpath,'$ORIGIN' -ldl -pthread -lm \
            -o "$out/$output"
        # The binary records the SONAME libSDL3.so.0, so ship the library under that name too.
        cp -L "$runtime" "$out/libSDL3.so.0"
        cp -L "$runtime" "$out/libSDL3.so"
        ;;
    windows-*)
        "$ZIG" c++ -target "$zig_target" -std=c++17 -O2 -s -Wall -Wextra -Wno-missing-field-initializers -Wno-missing-braces -Werror \
            -DVK_USE_SDL3 -DCJSON_HIDE_SYMBOLS -DSODIUM_STATIC \
            -Ideps/sodium-"$target"/include -I"$SDL3_PREFIX/include" \
            portable/vkport.cpp portable/vkruntime.cpp portable/vkai.cpp portable/vkjson.cpp portable/vkpy.cpp \
            portable/vklang.cpp portable/vkcrypto.cpp portable/vknative.cpp portable/vkmodules.cpp portable/vkblocks.cpp portable/vkcompiler.cpp portable/vkcore.cpp portable/vknumeric.cpp portable/vkclock.cpp portable/vkfile.cpp \
            portable/vkpackage.cpp portable/vkpython.cpp portable/vkemulator.cpp \
            deps/sodium-"$target"/lib/libsodium.a -L"$SDL3_PREFIX/lib" \
            "$sdl_library" -lws2_32 -lm \
            -o "$out/$output"
        cp "$runtime" "$out/SDL3.dll"
        ;;
esac

if [ -f "$SDL3_PREFIX/share/licenses/SDL3/LICENSE.txt" ]; then
    cp "$SDL3_PREFIX/share/licenses/SDL3/LICENSE.txt" "$out/SDL3-LICENSE.txt"
elif [ -f "$SDL3_PREFIX/LICENSE.txt" ]; then
    cp "$SDL3_PREFIX/LICENSE.txt" "$out/SDL3-LICENSE.txt"
fi
cp LICENSE "$out/LICENSE.txt"
cp third_party/libsodium/LICENSE "$out/LICENSE.libsodium.txt"
cp third_party/cjson/LICENSE "$out/LICENSE.cJSON.txt"
cp MANUAL.md "$out/MANUAL.md"
cp portable/EMULATOR.md "$out/EMULATOR.md"
cp portable/python_runtime.py "$out/python_runtime.py"
mkdir -p "$out/examples"
cp -R examples/. "$out/examples/"
echo "built $out/$output"
if command -v zip >/dev/null 2>&1; then
    archive="$PWD/dist/vektkove-emulator-$target.zip"
    rm -f "$archive"
    (cd "$out" && zip -q -r "$archive" .)
    echo "packaged $archive"
fi
