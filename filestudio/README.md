# Vektkove File Studio

by vektcash

A standalone, offline viewer and editor. It does not execute files or send them to a server. Open one file using the button or drag and drop it onto the window. Save with Cmd+S on macOS or Ctrl+S on Windows and Linux; Shift+Cmd/Ctrl+S opens Save As.

Supported extensions: `.py`, `.html`, `.pyc`, `.js`, `.c`, `.mjs`, `.m`, and `.h`. Valid UTF-8 text up to 8 MiB is editable. `.pyc`, invalid UTF-8, and text containing NUL are shown as read-only hex, limited to 64 KiB. Mixed line endings are shown as read-only text. Uniform line endings and UTF-8 BOMs are preserved.

Saving checks for changes made since the file was opened, then writes a temporary file and replaces the original. This check is not a lock: a concurrent write between the check and replacement can still be overwritten. Replacement preserves basic permission bits, but not ownership, extended attributes, hard links, or other filesystem metadata. Keep backups of important files. Save As uses the operating system's overwrite confirmation; selecting a symbolic link as its destination replaces the link rather than its target.

## Browser and Python versions

Open `index.html` in a browser with `file-format.js`, `renderer.js`, and `styles.css` beside it. In browser mode, Open and drag-and-drop work without Electron. Save downloads a copy; the original file is not changed, and the editor keeps your changes marked unsaved. Browser download settings determine where the copy goes.

Run `python3 filestudio.py` on macOS or Linux, or `py filestudio.py` on Windows. The Python version requires Python 3.10 or newer with Tkinter available; it uses only the standard library. It supports the same file types and read-only previews, but does not support drag-and-drop. It is a Python script, not a standalone executable.

## Desktop app and build

The packaged archive includes Electron and does not require Node.js or an internet connection to run. Extract the archive and launch the app inside. Linux requires standard desktop system libraries and a working Chromium sandbox. macOS packages are unsigned and not notarized, so Gatekeeper can block them; Windows may also display an unrecognized-app warning.

For development, install Node.js and run `npm ci`, `npm test`, `npm run test:ui`, `npm run test:browser`, and `npm start`. Test the Python version with `python3 -m unittest discover -s tests -p 'test_*.py'`; `python3 tests/gui_smoke.py` also checks the Python GUI on a machine with a display. Create archives with `npm run package:mac:x64`, `package:mac:arm64`, `package:win:x64`, `package:win:arm64`, `package:linux:x64`, or `package:linux:arm64`. Packaging downloads platform dependencies and may require platform-specific build tools. Cross-built archives must be tested on their target platforms.
