import importlib.util
from pathlib import Path
import sys
import tempfile
import tkinter as tk

module_path = Path(__file__).resolve().parents[1] / "filestudio.py"
spec = importlib.util.spec_from_file_location("filestudio", module_path)
studio = importlib.util.module_from_spec(spec)
sys.modules[spec.name] = studio
spec.loader.exec_module(studio)

with tempfile.TemporaryDirectory() as directory:
    path = Path(directory) / "example.py"
    path.write_text("before\n")
    root = tk.Tk()
    root.withdraw()
    try:
        app = studio.FileStudio(root)
        app.show(studio.load_document(path))
        app.editor.insert("end-1c", "after\n")
        root.update()
        assert app.dirty()
        app.save()
        assert path.read_text() == "before\nafter\n"
        assert not app.dirty()
        binary = Path(directory) / "example.pyc"
        binary.write_bytes(b"\x00\x01")
        app.show(studio.load_document(binary))
        assert app.editor.cget("state") == "disabled"
    finally:
        root.destroy()
print("Python GUI smoke test passed")
