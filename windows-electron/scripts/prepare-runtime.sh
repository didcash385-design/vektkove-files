#!/bin/sh
set -eu

SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
APP_DIR=$(CDPATH= cd -- "$SCRIPT_DIR/.." && pwd)
REPO_DIR=$(CDPATH= cd -- "$APP_DIR/.." && pwd)
SOURCE_ROOT=${VEKTKOVE_EMULATOR_DIR:-"$REPO_DIR/dist/emulator"}
DESTINATION="$APP_DIR/runtime"

node "$SCRIPT_DIR/verify-runtime.cjs" "$SOURCE_ROOT"

for architecture in windows-x64 windows-arm64; do
  source_directory="$SOURCE_ROOT/$architecture"
  for required in vk.exe SDL3.dll python_runtime.py SDL3-LICENSE.txt; do
    if [ ! -f "$source_directory/$required" ]; then
      echo "Missing $source_directory/$required. Build the Windows SDL3 runner first." >&2
      exit 1
    fi
  done
  mkdir -p "$DESTINATION/$architecture"
  cp "$source_directory/vk.exe" "$DESTINATION/$architecture/vk.exe"
  cp "$source_directory/SDL3.dll" "$DESTINATION/$architecture/SDL3.dll"
  cp "$source_directory/python_runtime.py" "$DESTINATION/$architecture/python_runtime.py"
  cp "$source_directory/SDL3-LICENSE.txt" "$DESTINATION/$architecture/SDL3-LICENSE.txt"
done

tar -xOf "$REPO_DIR/deps/libsodium-1.0.20.tar.gz" libsodium-1.0.20/LICENSE > "$DESTINATION/LICENSE.libsodium.txt"
cp "$REPO_DIR/third_party/cjson/LICENSE" "$DESTINATION/LICENSE.cJSON.txt"
echo "Prepared x64 and ARM64 Vektkove runtimes in $DESTINATION."
