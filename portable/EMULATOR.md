# Portable UI emulator

The portable runner can optionally render Vektkove UI controls with SDL3:

```sh
vk run examples/button_callbacks.vk --emulate
```

The ordinary `vk run` behavior is unchanged. An emulator-enabled build is
required; builds without SDL3 report an error when `--emulate` is requested.
The renderer supports windows, labels, buttons, text inputs, bindings, button
callbacks, 2D rectangles and circles, and a live 3D viewport. Game scenes
support frame callbacks, gravity, velocity, forces, physics, collisions, and
collision enter/exit variables. 3D scenes also support primitives, OBJ meshes,
camera and light setup, spin, follow, animation, key movement, and voxel
editing. `ui_color` colors the next control. `ui_note` plays a plain sine tone and `ui_sound` plays WAV files when the window opens; instrument samples, other formats, and other native-only UI effects are not implemented.
The 3D renderer sorts triangles far-to-near rather than using a depth buffer,
so intersecting geometry may render imperfectly. OBJ import currently loads
geometry only; materials and textures are not imported.

## Building

Install SDL3 development files for the exact target architecture. Linux builds
use the native C compiler and libsodium built for the native Linux architecture;
run them on the target architecture. Windows cross-builds use Zig and the
matching MinGW or Visual C SDL3 import library.
The SDL3 prefix must contain `include/SDL3/SDL.h`, a linkable SDL3 library under
`lib/`, and the target runtime library (`bin/SDL3.dll` on Windows or
`lib/libSDL3.so` on Linux). Then run:

```sh
SDL3_PREFIX=/path/to/SDL3 ZIG=/path/to/zig \
  portable/build-emulator.sh windows-x64
```

The build script accepts `linux-x64`, `linux-aarch64`, `windows-x64`, and
`windows-arm64`. Outputs are written to `dist/emulator/<target>/`. Windows
packages include `SDL3.dll`; the bundled SDL3 DLL is the only non-system DLL
required by the tested Windows builds. Linux builds require `libSDL3.so` and
platform graphics and C runtime libraries. Linux emulator builds have not been
validated and are not included in the 2.1.1 release.

The command-line emulator was tested using SDL3 3.4.20. The upstream Windows
development archives and runtime DLLs are available from the
[SDL 3.4.20 release](https://github.com/libsdl-org/SDL/releases/tag/release-3.4.20).
The Windows x64 MinGW development ZIP has SHA-256
`5d321d3d2d499cfabad3023921e4b56bbec03558060f4e195ce626d200126442`; the
Visual C development ZIP has SHA-256
`1ec3009655ee37b1f73e52b3b120acc5afd8abaf9532f3303b1bf1dfe91b5969`.

On a host with SDL3 development files installed, run
`make vkport-emulator SDL3_PREFIX=/path/to/SDL3` to build a local runner.
`make emulator-test SDL3_PREFIX=/path/to/SDL3` checks widget input events and
2D physics. `make emulator-integration-test SDL3_PREFIX=/path/to/SDL3` checks
bound input, callback dispatch, 2D and 3D frame callbacks, collision variables,
3D callback actions, and OBJ mesh import using SDL's dummy video driver.
