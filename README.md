Read the [complete Vektkove manual](MANUAL.md) for editor, language, UI Maker, command-line, and VKLINK instructions. The editor and launcher follow the Mac's light or dark appearance. Use **A-** and **A+**, or the View menu, to adjust code and output text size. Select the **Manual** tab to search command names, filter by Code, Logic, Math, Text, or UI, switch between All, 2D, and 3D command tabs, sort command spellings A-Z or group them by category, and page through all results.
To rebuild, install Apple Command Line Tools and run `make` in this folder. Run `make test` for the interpreter, native UI, and command-line checks. The build contains both x86_64 and arm64 macOS slices. Tests run on the host architecture.
# Vektkove 2.3.0

Vektkove is a custom programming language with a native Mac editor and a Windows Electron desktop editor. `.vk` source is compiled to Vektkove's `VK01` bytecode and executed by its interpreter. Optional AI commands use `curl` and a separately provided local or hosted model; ordinary programs do not require an AI service.

The portable C++ core and SDL3 runner are version 2.3.0, independently versioned from the Objective-C macOS editor and Electron desktop apps. The C++ runtime supports nested functions, closures, concurrent tasks, and worker-owned UI windows when SDL3 emulation is enabled. The Python-subset translator now handles chained `elif` branches, augmented assignments, and positive or negative `range` steps; see the 2.3.0 manual and [portable/EMULATOR.md](portable/EMULATOR.md).

## Versioned Files

The repository's `platforms/<os>/<architecture>/<version>/` folders contain separate Windows, Linux, and macOS downloads for published versions. Each download folder includes its version's manual. Older releases also provide `with-manual` archives; the original Windows ZIPs remain available for WinGet. Full source bundles are under `source/<version>/`; the repository root contains the current source. Windows and Linux provide the portable command-line runner. A Windows Electron editor is in development; it has not been released. Windows and Linux SDL3 emulator runners support live 2D and 3D scenes; Linux x64 and aarch64 builds and emulator tests run in CI.

Download a 2.1.1 archive for your operating system and CPU from the [2.1.1 release](https://github.com/didcash385-design/vektkove-files/releases/tag/v2.1.1). Extract the macOS archive to open `Vektkove.app` and `VektkoveLauncher.app`. Choose x64 for Intel Macs or arm64 for Apple Silicon.

The 2.1.2 desktop apps are a separate project line and are not part of the 2.3.0 C++ core release. The Windows and Linux Electron editors remain incomplete previews with a narrower runner than the macOS native app. Run `Set-VektkoveDefault.ps1` (Windows) or `set-vektkove-default.sh` (Linux) to make `.vk` files run in the launcher.

For Ubuntu and other Linux distributions, choose the x64 archive for Intel/AMD or arm64 for AArch64 systems, extract it, and run:

```sh
tar -xzf vektkove-2.1.1-linux-x64.tar.gz
./vk --version
./vk run examples/hello.vk
```

Replace `linux-x64` with `linux-arm64` for ARM64. These are statically linked Linux command-line builds; they do not include the graphical editor or render 2D/3D windows. AI commands additionally require `curl` and a configured model service.

## Start

On an Intel or Apple Silicon Mac running macOS 11 or newer, open `Vektkove.app`. Use **Open Folder** to show your project's files in the left explorer; expand folders and select a text file to edit it. Use the file-plus and folder-plus icons to create items in the selected folder, and the refresh icon to pick up external changes. Hover over an icon to see its name. Existing files are not overwritten. The editor can save `.vk` programs, compile `.vkb` bytecode, and build native windows.

Select **Test Code** to open `VektkoveLauncher.app` (a copy is bundled inside `Vektkove.app`, and the editor also checks its own folder, `/Applications`, and `~/Applications`) and test the current editor contents, including unsaved edits. The launcher shows output, compile errors, and runtime errors, and opens windows made by the program. It can also be opened independently to choose and test a `.vk` file. Both apps are unsigned; macOS may require you to open them from Finder's context menu after reviewing them.

The editor and launcher follow the Mac's light or dark appearance. Use **A-** and **A+**, or the View menu, to adjust code and output text size. Select the **Manual** tab to search command names, filter by Code, Logic, Math, Text, or UI, sort commands A-Z or group them by category, and page through the results.

To rebuild, install Apple Command Line Tools and run `make` in this folder. Run `make test` for the interpreter, native UI, and command-line checks. The build contains both x86_64 and arm64 macOS slices. Tests run on the host architecture.

## Two macOS editions (source builds)

The current source can also build two separate, unpublished macOS apps:

- **Ovektkove.app** is the Objective-C native editor, UI Maker and 3D editor.
  It includes its own OvektkoveLauncher. Its language implementation also uses
  shared C++ components.
- **Vektkove.app** is the C++/SDL program runner, not an editor. Open it and
  choose a `.vk` source or `.vkb` bytecode file; it displays program windows
  using SDL and shows output or errors when the program ends. It does not
  provide an interactive terminal or open encrypted `.vebr` files through the
  picker. Its UI support is the subset described in
  [portable/EMULATOR.md](portable/EMULATOR.md), not native-editor parity.

With an SDL3 development installation for the target Mac architecture, build
and test both without overwriting the existing apps:

```sh
make macos-editions-test SDL3_PREFIX=/path/to/SDL3
```

The apps are written to `build/macos-editions/`. The native edition is built
for Intel and Apple Silicon; the C++ edition targets the build host by default
and requires a matching SDL3 library. Set `MACOS_SDL_ARCH=arm64` or
`MACOS_SDL_ARCH=x86_64` when using a matching cross-architecture SDL3
installation. The C++ edition defaults to macOS 13 or later; set
`MACOS_SDL_MIN_VERSION` only when the SDL3 library supports that deployment
target. Set `EDITIONS_DIR` to a different directory to keep builds for
different architectures side by side. The C++ edition has been tested on
Intel/macOS 13 and cross-compiled for Apple Silicon; the Apple Silicon build
has not been run. These builds do not register themselves as the default `.vk`
handler and are not signed or notarized for distribution.

## Write And Run

Each instruction occupies a line. Names are case-insensitive; variables are case-sensitive. Use `$name` to read a variable, double quotes for text, and `#` for comments. Strings use JSON escapes such as `\n` and `\"`. Numeric values are finite decimal numbers. Commands that change a variable take its name without `$`.

```text
text greeting "Hello!"
out $greeting
set total 2
add total 3
out $total
halt
```

`./vk run examples/hello.vk` runs source in Terminal. `./vk compile examples/hello.vk hello.vkb` produces bytecode, and `./vk run hello.vkb` runs it. For encrypted bytecode, use `./vk keygen program.key`, `./vk compile examples/hello.vk program.vebr --key-file program.key`, then `./vk run program.vebr --key-file program.key`. Keep the separate 32-byte key file private and backed up; the CLI refuses to overwrite an existing key. `.vebr` encryption is authenticated, but anyone with access to the key can run the program, and the macOS editor/launcher do not open `.vebr` files. Use `./vk --help` for terminal commands. The portable runner can display a limited UI subset with `vkport run program.vk --emulate` when built with SDL3; see [portable/EMULATOR.md](portable/EMULATOR.md) for its scope and build steps. UI programs must start with `import ui` before their first UI instruction. The fixed `terminal_run` utilities support only `help`, `date`, and `pwd`; `terminal_echo` prints text without invoking a shell or launching external processes. `cite author title year url` formats a supplied author-date citation without looking up sources. `./vk keywords` lists command spellings.

Use the ordinary arithmetic instructions with a variable and numeric operand, for example `set total 1e300`, `add total 1e300`, or `divide total 2`. The runtime uses finite double-precision numbers, so operations that overflow to infinity report an error.

Reusable functions support positional parameters, local variables, recursion, and returned values. `./vk transpile-python examples/python_subset.py example.vk` translates the documented Python subset to inspectable Vektkove source; `vkport` provides the same translator. `vk run-python script.py [arguments ...]` provides full CPython semantics, including classes, exceptions, sets, and standard-library modules; [examples/python_full.py](examples/python_full.py) demonstrates local file, JSON, HTTP, and threading use. Missing imports and a project `requirements.txt` are offered for installation into an isolated per-project environment after confirmation. Use `vk install 1` to add the VKTorch extra, including upstream PyTorch, to the current project's isolated environment. Review extras before installing: Python packages and extra files may execute third-party code. The translator itself remains a limited subset; see [MANUAL.md](MANUAL.md#python-subset-translator) for its exact limits.

After installation, run Python through Vektkove so it uses the project's environment:

```python
import torch
import vktorch
```

```sh
vk run-python script.py
```

VKTorch is an import shim for upstream PyTorch, not a modified PyTorch distribution. PyTorch wheel availability depends on the platform and Python version; pip reports installation failures.

## Instructions

| Instruction | Operands | Effect |
| --- | --- | --- |
| `text`, `set` | name value | Set a text or numeric variable; `text` converts its value to text. |
| `add`, `subtract`, `multiply`, `divide`, `modulo`, `power` | name value | Update a numeric variable. |
| `concat`, `format` | name values | Build strings by joining values or expanding `{variable}` placeholders. |
| `scope`, `end_scope` | none | Run a nested block with temporary variables and restore prior values on exit. |
| `list`, `map` | name | Create ordered lists or key-value maps for structured state. |
| `upper`, `lower`, `length` | name | Change text case or replace it with its UTF-16 length. |
| `equal`, `not_equal`, `less`, `less_equal`, `greater`, `greater_equal` | name value | Replace the variable with `1` or `0`. Ordering requires numbers. |
| `and`, `or` | name value | Numeric boolean operations. |
| `not`, `negate`, `abs`, `round`, `floor`, `ceil`, `sqrt` | name | Update a numeric variable. |
| `out` | value | Write a line to the output. |
| `label`, `jump` | name | Mark a location or jump to it. |
| `if`, `unless` | value label | Jump when the value is true or false. Zero and empty text are false. |
| `halt` | none | Stop the program. |
| `import ui` | module | Enable UI instructions; place it before `window` and all UI controls. |
| `window` | title width height | Create a window; this must precede UI controls. |
| `ui_label`, `ui_input` | text x y width height | Add a label or text input. Coordinates start at the top left. |
| `ui_button` | text x y width height message | Add a button that displays the message when clicked. `{input}` inserts the first input's current text; `{placeholder}` inserts the text from the input with that placeholder. |
| `ui_id` | id | Name the preceding label, input, or button for later bindings. IDs must be unique. |
| `ui_bind` | id variable | Bind an input or label to a previously defined text variable. Inputs update the variable and all labels or inputs bound to it. |
| `ui_scene3d` | x y width height | Add an interactive native 3D viewport. |
| `ui_camera3d` | x y z | Position the scene camera, looking toward the origin. |
| `ui_light3d` | x y z intensity | Add a white point light. |
| `ui_box3d`, `ui_sphere3d`, `ui_cylinder3d`, `ui_cone3d`, `ui_torus3d`, `ui_plane3d` | position, dimensions, color | Add a colored 3D primitive; see `examples/scene3d.vk` and `MANUAL.md` for operands. |
| `ui_spin3d` | id seconds | Continuously rotate a named primitive around its Y axis. |
| `cite` | author title year url | Format a supplied citation as `Author. (Year). Title. URL`. |
| `ui_color` | "#RRGGBB" | Set the background color of subsequent labels, inputs, and buttons. Put the color in quotes. |
| `min`, `max` | name value | Store the smaller or larger number. |
| `sin`, `cos`, `tan`, `asin`, `acos`, `atan` | name | Calculate trigonometric functions in radians. |
| `log`, `log10`, `exp`, `sign`, `truncate` | name | Calculate a logarithm, exponential, sign, or integer part. |
| `is_number`, `is_text`, `empty` | name | Replace the variable with a type or emptiness check. |
| `trim`, `contains`, `starts_with`, `ends_with`, `replace` | name and values | Trim, inspect, or replace text. See the Manual tab for operands. |

The interpreter has no fixed instruction-count, output-size, or UI-element ceiling. Available memory and runtime duration remain practical constraints; programs with unbounded loops continue until stopped. Division by zero, invalid operations, and missing variables or labels report errors.

## Encoding and Compression

Use `vk formats` to list the supported codecs. `vk encode base64 input.txt output.txt` and `vk decode base64 input.txt output.txt` transform files; omit the paths or use `-` for standard input or output. The engine includes Base64/Base64URL, Base32/Base32hex, hexadecimal, Base58, ASCII85, URL/form, HTML, quoted-printable, ROT13/47, binary, and JSON codecs, plus DEFLATE, zlib, gzip, Zstandard, and LZ4. For example, `vk encode zstd+base64 input.txt output.txt` and `vk decode base64+zstd output.txt restored.txt` reverse each other. In `.vk` programs, `encode name "base64"` and `decode name "base64"` update an existing text variable. The Zstandard decoder supports compressed blocks, while its encoder writes valid raw/RLE frames and does not generally reduce size. See the manual and [examples/codecs.vk](examples/codecs.vk) for formats and limits.

## AI Questions

`ai_config`, `train`, `ai_ask`, and `ai_clear` let programs gather reference text and ask an Ollama or OpenAI-compatible model questions. `train` adds context; it does not retrain model weights. See [examples/ai.vk](examples/ai.vk) and the manual for setup, limits, and privacy details.

`train "code"` and `train "file"` for `.vk` files add compiler-checked instruction trees, and `train "synthetic"` adds three deterministic arithmetic examples. `vk check`, `vk ast`, and `vk score` check and export source without executing it; the syntax score is not a full RL system or correctness guarantee. In the macOS editor, **AI Code** can generate source through Ollama or an OpenAI-compatible service, with a masked optional API key and a review step before replacement.

## Platforms

| Platform | What is provided | Status |
| --- | --- | --- |
| macOS Intel (x86_64) and Apple Silicon (arm64) | Editor, launcher, UI Maker, manual, `vk` command line | Universal binaries. Tested on an Intel Mac; the arm64 slice builds but was not run. |
| Linux x64 and aarch64 | `vk` command-line compiler and runner; SDL3 emulator runner | Linux SDL3 emulator builds and tests run in CI; the runner requires SDL3 and platform graphics libraries. |
| Windows x64 and ARM64 | `vk.exe` command-line compiler and runner; SDL3 emulator bundles | The emulator supports 2D and 3D live scenes; see [portable/EMULATOR.md](portable/EMULATOR.md). |

The Linux and Windows CLI is in `portable/vkport.cpp`, with its C++17 bytecode interpreter in `portable/vkruntime.cpp`. It and the macOS engine share the bytecode compiler in `portable/vkcompiler.cpp` and control-flow preparation, function targets, and branching in `portable/vkcore.cpp`; the rest of their execution engines are still separate. Windows and Linux SDL3 runners support game-frame callbacks, physics, collisions, 3D primitives and OBJ meshes, camera and light setup, and voxel editing. They do not include the graphical editor or UI Maker. Linux builds require SDL3 and system graphics libraries. See [portable/EMULATOR.md](portable/EMULATOR.md) for build dependencies and remaining limitations. Use `vk --help`, `vk run program.vk`, `vk compile program.vk out.vkb`, `vk transpile-python program.py`, or `vk keyword-count`. Windows installation and terminal usage are described in [portable/WINDOWS.md](portable/WINDOWS.md).

## VKLINK Chat

Run `./vkport chat listen 0.0.0.0 54321` on a Mac, or `vk chat listen 0.0.0.0 54321` on Linux or Windows, on the computer accepting a connection. On the other computer run `./vkport chat connect HOST 54321` on Mac or `vk chat connect HOST 54321` on Linux or Windows. Replace `HOST` with the listener's reachable IP address or hostname. Both peers must enter the same strong, independently shared passphrase when prompted. Each listener accepts one peer. VKLINK/2 uses libsodium Argon2id and authenticated XChaCha20-Poly1305 secret streams for UTF-8 messages up to 16,384 bytes. Received messages are never executed as code. VKLINK/2 is incompatible with the earlier plaintext VKLINK/1.

Use a unique, high-entropy passphrase shared securely beforehand: a weak passphrase can be guessed offline. This protocol authenticates possession of that shared passphrase, not individual identities; it does not provide forward secrecy, and addresses and connection metadata remain visible. It has not had an independent security audit. Bind only to a trusted network and avoid exposing the listener to the public internet. Firewalls may need to allow the chosen port.

To compare the portable runner with the macOS engine, `portable/difftest.sh` and `portable/fuzz.py` run the same programs through both and compare the compiled bytecode, output, exit status, and first error line. `make test` also exercises a local VKLINK chat session. Cross-build Linux and Windows targets with `ZIG=/path/to/zig portable/build-portable.sh`; build Windows release ZIPs with `ZIG=/path/to/zig bash portable/package-windows.sh`. Outputs are written to `dist/`.

## UI Maker

Open **UI Maker** in the app, or choose **3D Editor** for the 3D scene tools. An empty design starts with a 3D scene; an existing design is preserved. Choose a starter layout or add labels, input fields, and buttons. Drag an object to move it, or drag its bottom-right corner to resize it. The canvas grid snaps positions and sizes by default; change its spacing or turn snapping off. Duplicate the selected control, edit its ID and binding variable in the table, and set its color with the color well. **Draw** immediately applies generated source to the editor and opens a live line-numbered view. **Apply Code** remains available from the maker toolbar. Import startup sounds and preview the design. UI source begins with `import ui`; attach a named `ui_onclick` callback in source when you need custom button behavior. See [examples/button_callbacks.vk](examples/button_callbacks.vk) and [MANUAL.md](MANUAL.md).

For native 3D scenes, write `.vk` source directly or use UI Maker; see `examples/scene3d.vk` and `examples/code3d.vk`. Select Basic for Vektkove's original rasterizer or Regular for the Mini3D-based rasterizer by Linwei (MIT license). Both support camera orbit, Shift-drag pan, scroll zoom, point lights, primitive meshes, and continuous object rotation. See [third_party/mini3d/LICENSE](third_party/mini3d/LICENSE).

`examples/voxel3d.vk` demonstrates a flyable voxel world with mouse block placement and breaking. The manual describes the controls and 3D scripting commands; voxel edits are currently temporary and do not implement a full survival game.

`examples/boxphysics3d.vk` demonstrates shape-aware box-box and box-sphere collisions, including spinning boxes. Other 3D primitives still use approximate bounding spheres.

`examples/entity3d.vk` demonstrates rule-based object following, source-saved looping translation, and the `clamp` math instruction. `net_peer_count` reports accepted connection slots, not live peer status. The portable runner can encrypt a game archive with `encrypt-game` and `decrypt-game`; see the manual for passphrase and security limitations.

`track`, `track_count`, `track_add`, `track_min`, `track_max`, and `track_reset` provide editable local game statistics. `save` and `load` persist and restore all program variables, including trackers, as validated JSON; see `examples/game_state.vk`. For encryption at rest, package the complete game into an archive and use `encrypt-game`.

2D and 3D frame callbacks now expose `collision_entered` and `collision_exited` events, while `collision_count` reports unique contact pairs for the tick. See `examples/game2d.vk` and `examples/physics3d.vk`.