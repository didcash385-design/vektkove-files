#!/bin/sh
set -eu

SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
APP_DIR=$(CDPATH= cd -- "$SCRIPT_DIR/.." && pwd)
REPO_DIR=$(CDPATH= cd -- "$APP_DIR/.." && pwd)
SOURCE_ROOT=${VEKTKOVE_EMULATOR_DIR:-"$REPO_DIR/dist/emulator"}
PLATFORM=${VEKTKOVE_RUNTIME_PLATFORM:-windows}
extra_library=
DESTINATION="$APP_DIR/runtime"

case "$PLATFORM" in
  windows) architectures="windows-x64 windows-arm64"; executable=vk.exe; library=SDL3.dll ;;
  linux) architectures="linux-x64 linux-aarch64"; executable=vk; library=libSDL3.so; extra_library=libSDL3.so.0 ;;
  *) echo "Unsupported runtime platform: $PLATFORM" >&2; exit 1 ;;
esac

node "$SCRIPT_DIR/verify-runtime.cjs" "$SOURCE_ROOT" "$PLATFORM"
rm -rf "$DESTINATION"

for architecture in $architectures; do
  source_directory="$SOURCE_ROOT/$architecture"
  # The Electron app names the 64-bit ARM Linux folder linux-arm64.
  target_name=$(echo "$architecture" | sed 's/linux-aarch64/linux-arm64/')
  for required in "$executable" "$library" python_runtime.py SDL3-LICENSE.txt; do
    if [ ! -f "$source_directory/$required" ]; then
      echo "Missing $source_directory/$required. Build the SDL3 runner first." >&2
      exit 1
    fi
  done
  mkdir -p "$DESTINATION/$target_name"
  cp "$source_directory/$executable" "$DESTINATION/$target_name/$executable"
  cp "$source_directory/$library" "$DESTINATION/$target_name/$library"
  if [ -n "$extra_library" ]; then cp "$source_directory/$extra_library" "$DESTINATION/$target_name/$extra_library"; fi
  cp "$source_directory/python_runtime.py" "$DESTINATION/$target_name/python_runtime.py"
  cp "$source_directory/SDL3-LICENSE.txt" "$DESTINATION/$target_name/SDL3-LICENSE.txt"
  chmod +x "$DESTINATION/$target_name/$executable"
done

tar -xOf "$REPO_DIR/deps/libsodium-1.0.20.tar.gz" libsodium-1.0.20/LICENSE > "$DESTINATION/LICENSE.libsodium.txt"
cp "$REPO_DIR/third_party/cjson/LICENSE" "$DESTINATION/LICENSE.cJSON.txt"
echo "Prepared $PLATFORM Vektkove runtimes in $DESTINATION."
