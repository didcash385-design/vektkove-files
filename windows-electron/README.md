# Vektkove Windows desktop app

This Electron app targets Vektkove 2.1.2 on Windows (x64/ARM64) and Linux (x64/arm64; build with `npm run package:linux:x64` or `:arm64`, with `set-vektkove-default.sh` to register `.vk`). It
provides a project explorer, source editor, compile and run actions, searchable
manual, UI Maker, 3D scene builder, and optional OpenAI/Ollama code generation.
UI programs run with the bundled SDL3 emulator; keep the application folder
together so its matching `vk.exe` and `SDL3.dll` remain available.

The intended app archive is architecture-specific (AMD64/x64 or ARM64). It contains
both runner architectures, while Electron selects the runtime matching the
installed app architecture. Current source builds bundle the 2.3.0 portable
runner, independently versioned from the 2.1.2 Electron app. Its UI Maker and
3D editor implement only a subset
of the macOS designer's features, and the SDL emulator does not support all
native UI effects. It is not yet a full-parity replacement for the Mac apps.
The 2D designer supports drag, resize, grid snapping, IDs, bindings, color
source generation, and duplication, along with form starter layouts. The
emulator applies control colors; form templates provide
layouts and default button messages, not complete app logic. The 3D designer supports
six primitive shapes, OBJ model import, camera, gravity, object IDs, physics,
velocity, and spin. Imported OBJ paths must remain accessible when the program
runs; OBJ materials and textures are not loaded. The separate launcher can
test the current unsaved editor contents or open a `.vk` file independently.
The 2D Game starter layout and circle/rectangle controls are available.
The emulator plays `ui_note` tones and WAV `ui_sound` files; sound import in the designer remains unavailable.

To run `.vk` files by double-clicking them, run `Set-VektkoveDefault.ps1` beside
`Vektkove.exe` (right-click, Run with PowerShell). It registers the app for the
current user only. Opening a `.vk` path (`Vektkove.exe program.vk`) runs it in
the launcher; opening the app without a path starts the editor.

## Build and test

From this directory, install Node.js 22.12 or newer and run:

```sh
npm ci
npm test
npm run test:electron
npm run package:win:x64
npm run package:win:arm64
```

Packaging expects SDL3-enabled Vektkove runners and their `SDL3.dll` files in
the repository's `dist/emulator/windows-x64` and
`dist/emulator/windows-arm64` folders. The `prepare-runtime` script checks the
expected runner version (2.3.0 for current source builds) and that both the
executable and DLL match
the expected architecture; it copies the required runtime files and licenses
into this app's ignored staging folder. To use
different build outputs, set `VEKTKOVE_EMULATOR_DIR` to their parent folder.

To build the runners from source, follow
[`../portable/EMULATOR.md`](../portable/EMULATOR.md) for each Windows
architecture and use `ZIG` and `SDL3_PREFIX` for the matching SDL3 SDK. The
build process needs SDL3 headers/import libraries and the matching DLLs.

The main process owns filesystem dialogs, project validation, and child
processes. The renderer has no Node.js integration; `preload.ts` exposes only
the typed operations needed by the editor.
