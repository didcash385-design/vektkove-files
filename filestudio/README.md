# Vektkove File Studio

by vektcash

A standalone, offline viewer and editor. It does not execute files or send them to a server. Open one file using the button or drag and drop it onto the window. Save with Cmd+S on macOS or Ctrl+S on Windows and Linux; Shift+Cmd/Ctrl+S opens Save As.

Supported extensions: `.py`, `.html`, `.pyc`, `.js`, `.c`, `.mjs`, `.m`, and `.h`. Valid UTF-8 text up to 8 MiB is editable. `.pyc`, invalid UTF-8, and text containing NUL are shown as read-only hex, limited to 64 KiB. Mixed line endings are shown as read-only text. Uniform line endings and UTF-8 BOMs are preserved.

Saving checks for changes made since the file was opened, then writes a temporary file and replaces the original. This check is not a lock: a concurrent write between the check and replacement can still be overwritten. Replacement preserves basic permission bits, but not ownership, extended attributes, hard links, or other filesystem metadata. Keep backups of important files. Save As uses the operating system's overwrite confirmation; selecting a symbolic link as its destination replaces the link rather than its target.

## Run and build

The packaged archive includes Electron and does not require Node.js or an internet connection to run. Extract the archive and launch the app inside. Linux requires standard desktop system libraries and a working Chromium sandbox. macOS packages are unsigned and not notarized, so Gatekeeper can block them; Windows may also display an unrecognized-app warning.

For development, install Node.js and run `npm ci`, `npm test`, `npm run test:ui`, and `npm start`. Create archives with `npm run package:mac:x64`, `package:mac:arm64`, `package:win:x64`, `package:win:arm64`, `package:linux:x64`, or `package:linux:arm64`. Packaging downloads platform dependencies and may require platform-specific build tools. Cross-built archives must be tested on their target platforms.
