#!/usr/bin/env python3
"""Offline File Studio, using only Python's standard library and Tk."""

import hashlib
import os
from pathlib import Path
import re
import stat
import sys
import tempfile
import tkinter as tk
from dataclasses import dataclass
from tkinter import filedialog, messagebox

EXTENSIONS = {".py", ".html", ".pyc", ".js", ".c", ".mjs", ".m", ".h"}
MAX_TEXT_BYTES = 8 * 1024 * 1024
PREVIEW_BYTES = 64 * 1024


@dataclass
class Document:
    path: Path
    name: str
    text: str
    editable: bool
    reason: str = ""
    line_ending: str = "\n"
    bom: bool = False
    digest: str = ""
    mode: int = 0o666


def hex_preview(data: bytes) -> str:
    rows = []
    for offset in range(0, len(data), 16):
        part = data[offset:offset + 16]
        hexadecimal = " ".join(f"{byte:02x}" for byte in part)
        ascii_text = "".join(chr(byte) if 32 <= byte <= 126 else "." for byte in part)
        rows.append(f"{offset:08x}  {hexadecimal:<47}  |{ascii_text}|")
    return "\n".join(rows)


def load_document(filename: str | Path) -> Document:
    selected = Path(filename)
    extension = selected.suffix.lower()
    if extension not in EXTENSIONS:
        raise ValueError("Unsupported file type. Choose .py, .html, .pyc, .js, .c, .mjs, .m or .h.")
    resolved = selected.resolve(strict=True)
    with resolved.open("rb") as source:
        before = os.fstat(source.fileno())
        if not stat.S_ISREG(before.st_mode):
            raise ValueError("Choose a regular file.")
        binary = extension == ".pyc"
        if not binary and before.st_size > MAX_TEXT_BYTES:
            raise ValueError("Text files must be 8 MiB or smaller.")
        data = source.read(min(before.st_size, PREVIEW_BYTES) if binary else before.st_size + 1)
        after = os.fstat(source.fileno())
        if (before.st_size != after.st_size or before.st_mtime_ns != after.st_mtime_ns
                or (not binary and len(data) != before.st_size)):
            raise ValueError("The file changed while it was being opened. Try again.")

    def readonly(reason: str, content: str, truncated: bool = False) -> Document:
        if truncated:
            reason += " Showing the first 64 KiB."
        return Document(resolved, selected.name, content, False, reason)

    if binary:
        return readonly("Compiled Python bytecode is shown as a read-only hex preview.",
                        hex_preview(data), before.st_size > len(data))
    bom = data.startswith(b"\xef\xbb\xbf")
    try:
        text = (data[3:] if bom else data).decode("utf-8")
    except UnicodeDecodeError:
        return readonly("This file is not valid UTF-8, so it is shown as a read-only hex preview.",
                        hex_preview(data[:PREVIEW_BYTES]), len(data) > PREVIEW_BYTES)
    if "\0" in text:
        return readonly("This file contains binary data, so it is shown as a read-only hex preview.",
                        hex_preview(data[:PREVIEW_BYTES]), len(data) > PREVIEW_BYTES)
    crlf = "\r\n" in text
    lf = bool(re.search(r"(?<!\r)\n", text))
    cr = bool(re.search(r"\r(?!\n)", text))
    if sum((crlf, lf, cr)) > 1:
        return readonly("Mixed line endings are read-only to avoid changing the file.", text)
    return Document(resolved, selected.name, text.replace("\r\n", "\n").replace("\r", "\n"), True,
                    line_ending="\r\n" if crlf else "\r" if cr else "\n", bom=bom,
                    digest=hashlib.sha256(data).hexdigest(), mode=stat.S_IMODE(before.st_mode))


def save_document(document: Document, text: str, destination: str | Path | None = None) -> Document:
    if not document.editable:
        raise ValueError("This file is read-only.")
    if "\0" in text:
        raise ValueError("Text cannot contain NUL characters.")
    target = Path(os.path.abspath(destination)) if destination is not None else document.path
    target = target.parent.resolve(strict=True) / target.name
    if target.suffix.lower() not in EXTENSIONS - {".pyc"}:
        raise ValueError("Choose a supported text-file extension.")
    encoded = text.replace("\r\n", "\n").replace("\r", "\n").replace("\n", document.line_ending).encode("utf-8")
    data = (b"\xef\xbb\xbf" if document.bom else b"") + encoded
    if len(data) > MAX_TEXT_BYTES:
        raise ValueError("Text files must be 8 MiB or smaller.")
    if target == document.path:
        current = load_document(document.path)
        if not current.editable or current.digest != document.digest:
            raise ValueError("The file changed on disk. Reopen it or use Save As.")
    descriptor, temporary = tempfile.mkstemp(prefix=".vektkove-", suffix=".tmp", dir=target.parent)
    try:
        with os.fdopen(descriptor, "wb") as output:
            os.chmod(temporary, document.mode)
            output.write(data)
            output.flush()
            os.fsync(output.fileno())
        os.replace(temporary, target)
    finally:
        if os.path.exists(temporary):
            os.unlink(temporary)
    return load_document(target)


class FileStudio:
    def __init__(self, root: tk.Tk) -> None:
        self.root = root
        self.document: Document | None = None
        self.saved_text = ""
        self.root.title("Vektkove File Studio — by vektcash")
        self.root.geometry("1100x720")
        self.root.minsize(650, 400)
        self.root.configure(bg="#0b0d1a")

        header = tk.Frame(root, bg="#121527", padx=20, pady=14)
        header.pack(fill="x")
        tk.Label(header, text="V   FILE STUDIO", fg="#eeeaff", bg="#121527",
                 font=("Helvetica", 17, "bold")).pack(side="left")
        tk.Label(header, text="by vektcash", fg="#a69aca", bg="#121527",
                 font=("Helvetica", 11)).pack(side="left", padx=12)
        self.save_as_button = tk.Button(header, text="Save As", command=self.save_as, state="disabled")
        self.save_as_button.pack(side="right", padx=4)
        self.save_button = tk.Button(header, text="Save", command=self.save, state="disabled")
        self.save_button.pack(side="right", padx=4)
        tk.Button(header, text="Open file", command=self.open_file).pack(side="right", padx=4)

        self.path_label = tk.Label(root, text="Open a file to begin  •  Offline and private",
                                   fg="#b6add5", bg="#0b0d1a", anchor="w", padx=20, pady=12)
        self.path_label.pack(fill="x")
        self.notice = tk.Label(root, text="", fg="#f0c77b", bg="#0b0d1a", anchor="w", padx=20)
        self.notice.pack(fill="x")
        panel = tk.Frame(root, bg="#0b0d1a", padx=20, pady=10)
        panel.pack(fill="both", expand=True)
        scroll = tk.Scrollbar(panel)
        scroll.pack(side="right", fill="y")
        self.editor = tk.Text(panel, wrap="none", undo=True, bg="#17192d", fg="#f1edff",
                              insertbackground="#f1edff", selectbackground="#6554ab",
                              relief="flat", padx=14, pady=14, font=("Menlo", 13),
                              yscrollcommand=scroll.set, state="disabled")
        self.editor.pack(side="left", fill="both", expand=True)
        scroll.config(command=self.editor.yview)
        self.status = tk.Label(root, text="Ready when you are", fg="#9de4d0", bg="#121527",
                               anchor="w", padx=20, pady=8)
        self.status.pack(fill="x")
        self.editor.bind("<<Modified>>", self.on_modified)
        modifiers = ("Control", "Command") if sys.platform == "darwin" else ("Control",)
        for key in (f"<{modifier}-o>" for modifier in modifiers):
            root.bind(key, self.open_file)
        for key in (f"<{modifier}-s>" for modifier in modifiers):
            root.bind(key, self.save)
        for key in (f"<{modifier}-Shift-S>" for modifier in modifiers):
            root.bind(key, self.save_as)
        root.protocol("WM_DELETE_WINDOW", self.close)

    def contents(self) -> str:
        return self.editor.get("1.0", "end-1c")

    def dirty(self) -> bool:
        return bool(self.document and self.document.editable and self.contents() != self.saved_text)

    def on_modified(self, _event: tk.Event) -> None:
        if not self.editor.edit_modified():
            return
        self.editor.edit_modified(False)
        dirty = self.dirty()
        self.save_button.config(state="normal" if dirty else "disabled")
        self.status.config(text="Unsaved changes" if dirty else "All changes saved")
        self.root.title(f"{'● ' if dirty else ''}{self.document.name if self.document else ''} — File Studio")

    def show(self, document: Document) -> None:
        self.document = document
        self.editor.config(state="normal")
        self.editor.delete("1.0", "end")
        self.editor.insert("1.0", document.text)
        self.saved_text = self.contents()
        self.editor.edit_reset()
        self.editor.edit_modified(False)
        if not document.editable:
            self.editor.config(state="disabled")
        self.path_label.config(text=str(document.path))
        self.notice.config(text=document.reason)
        self.save_button.config(state="disabled")
        self.save_as_button.config(state="normal" if document.editable else "disabled")
        self.status.config(text="All changes saved" if document.editable else "Read-only preview")
        self.root.title(f"{document.name} — File Studio")

    def can_replace(self) -> bool:
        return not self.dirty() or messagebox.askyesno("Unsaved changes", "Discard your unsaved changes?", parent=self.root)

    def open_file(self, _event: tk.Event | None = None) -> str:
        if not self.can_replace():
            return "break"
        filename = filedialog.askopenfilename(parent=self.root, filetypes=[
            ("Supported files", "*.py *.html *.pyc *.js *.c *.mjs *.m *.h"), ("All files", "*")])
        if filename:
            try:
                self.show(load_document(filename))
            except (OSError, ValueError) as error:
                messagebox.showerror("Could not open file", str(error), parent=self.root)
        return "break"

    def save(self, _event: tk.Event | None = None) -> str:
        if self.document and self.dirty():
            try:
                self.show(save_document(self.document, self.contents()))
            except (OSError, ValueError, UnicodeError) as error:
                messagebox.showerror("Could not save file", str(error), parent=self.root)
        return "break"

    def save_as(self, _event: tk.Event | None = None) -> str:
        if self.document and self.document.editable:
            filename = filedialog.asksaveasfilename(parent=self.root, initialfile=self.document.name,
                                                    initialdir=str(self.document.path.parent))
            if filename:
                try:
                    self.show(save_document(self.document, self.contents(), filename))
                except (OSError, ValueError, UnicodeError) as error:
                    messagebox.showerror("Could not save file", str(error), parent=self.root)
        return "break"

    def close(self) -> None:
        if self.can_replace():
            self.root.destroy()


if __name__ == "__main__":
    FileStudio(tk.Tk()).root.mainloop()
