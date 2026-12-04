#!/bin/bash
# Cross-builds the portable Vektkove command-line runner for Linux and Windows.
# Requires a Zig compiler (https://ziglang.org/download/) as the C/C++ cross-compiler.
#   ZIG=/path/to/zig portable/build-portable.sh
# Output goes to dist/<platform>/ next to this repository's Makefile.
set -eu
cd "$(dirname "$0")/.."
ZIG="${ZIG:-zig}"
command -v "$ZIG" >/dev/null 2>&1 || [ -x "$ZIG" ] || { echo "Zig compiler not found. Set ZIG=/path/to/zig" >&2; exit 1; }

build() {  # name target output [extra flags]
  name="$1"; target="$2"; output="$3"; shift 3
  portable/build-sodium.sh "$name" >/dev/null
  mkdir -p "dist/$name"
  native_link=""
  case "$name" in linux-*) native_link="-ldl" ;; esac
  "$ZIG" c++ -target "$target" -std=c++17 -O2 -s -Wall -Wextra -Wno-missing-field-initializers -Wno-missing-braces -DCJSON_HIDE_SYMBOLS -DSODIUM_STATIC -Ideps/sodium-"$name"/include "$@" portable/vkport.cpp portable/vkruntime.cpp portable/vkai.cpp portable/vkjson.cpp portable/vkpy.cpp portable/vklang.cpp portable/vkcrypto.cpp portable/vknative.cpp portable/vkmodules.cpp portable/vkblocks.cpp portable/vkcompiler.cpp portable/vkcore.cpp portable/vknumeric.cpp portable/vkclock.cpp portable/vkfile.cpp portable/vkpackage.cpp portable/vkpython.cpp portable/vkemulator.cpp deps/sodium-"$name"/lib/libsodium.a $native_link -o "dist/$name/$output"
  echo "built dist/$name/$output"
}

case "${1:-all}" in
  all) platforms="linux-x64 linux-aarch64 windows-x64 windows-arm64" ;;
  --windows-only) platforms="windows-x64 windows-arm64" ;;
  *) echo "Usage: $0 [--windows-only]" >&2; exit 1 ;;
esac

if [ "${1:-all}" = all ]; then
  build linux-x64     x86_64-linux-musl   vk -lm -pthread
  build linux-aarch64 aarch64-linux-musl  vk -lm -pthread
fi
build windows-x64   x86_64-windows-gnu  vk.exe -lws2_32
build windows-arm64 aarch64-windows-gnu vk.exe -lws2_32

for dir in $platforms; do
  cp portable/python_runtime.py "dist/$dir/python_runtime.py"
  cp LICENSE "dist/$dir/LICENSE.txt"
  cp third_party/libsodium/LICENSE "dist/$dir/LICENSE.libsodium.txt"
  cp third_party/cjson/LICENSE "dist/$dir/LICENSE.cJSON.txt"
  mkdir -p "dist/$dir/examples"
  cp -R examples/. "dist/$dir/examples/"
done
echo "done"
