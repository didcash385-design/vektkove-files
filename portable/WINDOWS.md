# Vektkove for Windows

Vektkove for Windows is a terminal compiler and bytecode runner. Choose the x64
installer for Intel or AMD PCs, or the arm64 installer for Windows on ARM. The
installer adds `vk` to your user PATH; open a new PowerShell or Command Prompt:

```powershell
vk --help
vk --version
```

Portable ZIP archives are also available. Extract the appropriate archive and run
`vk.exe` from the extracted directory:

```powershell
.\vk.exe --help
.\vk.exe --version
.\vk.exe run examples\hello.vk
.\vk.exe compile examples\hello.vk hello.vkb
.\vk.exe run hello.vkb
.\vk.exe run-python script.py
```

The 2.1 development build's `run-python` command requires Python 3. If Python is missing, the CLI asks before directing
you to the official Python download page. Missing imports and a project
`requirements.txt` are installed only after confirmation, in a per-project
environment under your user profile. Keep `python_runtime.py` beside `vk.exe`.

To run the portable `vk` from any directory, add the directory containing `vk.exe`
to your user PATH. The installer removes its own PATH entry when uninstalled.
The WinGet submission is under review; automated WinGet installer tests have not
yet passed. The setup executables are unsigned, so Windows may show a warning.

The standard Windows builds do not include the macOS editor, launcher, or UI Maker.
The SDL3 emulator bundle is described in [EMULATOR.md](EMULATOR.md) and includes
`SDL3.dll`. It supports live 2D and 3D scenes, physics, collision callbacks, and
3D primitives and OBJ meshes. VKLINK chat is
available through `vk chat listen ADDRESS PORT` and `vk chat connect ADDRESS PORT`.
Use only a trusted network and a strong shared passphrase.

AI instructions require the Windows system `curl.exe` and either a running Ollama
model or an OpenAI-compatible service. See the included manual for setup and privacy.