import importlib.util
import os
from pathlib import Path
import sys
import tempfile
import unittest

module_path = Path(__file__).resolve().parents[1] / "filestudio.py"
spec = importlib.util.spec_from_file_location("filestudio", module_path)
studio = importlib.util.module_from_spec(spec)
sys.modules[spec.name] = studio
spec.loader.exec_module(studio)


class DocumentTests(unittest.TestCase):
    def setUp(self):
        self.directory = tempfile.TemporaryDirectory()
        self.addCleanup(self.directory.cleanup)
        self.root = Path(self.directory.name)

    def test_formats_and_read_only_previews(self):
        for extension in studio.EXTENSIONS:
            path = self.root / ("example" + extension)
            path.write_bytes(b"\x00\x01\xff" if extension == ".pyc" else b"hello\n")
            document = studio.load_document(path)
            self.assertEqual(document.editable, extension != ".pyc")
        for content in (b"\xff\xfe", b"one\0two", b"one\r\ntwo\n"):
            path = self.root / "example.js"
            path.write_bytes(content)
            document = studio.load_document(path)
            self.assertFalse(document.editable)
            with self.assertRaisesRegex(ValueError, "read-only"):
                studio.save_document(document, "overwrite")
            self.assertEqual(path.read_bytes(), content)
        path = self.root / "large.pyc"
        path.write_bytes(b"\xff" * (studio.PREVIEW_BYTES + 1))
        document = studio.load_document(path)
        self.assertIn("first 64 KiB", document.reason)
        self.assertEqual(len(document.text.splitlines()), studio.PREVIEW_BYTES // 16)

    def test_save_preserves_bom_line_endings_and_conflicts(self):
        path = self.root / "example.py"
        path.write_bytes(b"\xef\xbb\xbf\xef\xbb\xbfone\r\ntwo\r\n")
        path.chmod(0o755)
        document = studio.load_document(path)
        self.assertEqual(document.text, "\ufeffone\ntwo\n")
        document = studio.save_document(document, "\ufeffone\nthree\n")
        self.assertEqual(path.read_bytes(), b"\xef\xbb\xbf\xef\xbb\xbfone\r\nthree\r\n")
        if os.name != "nt":
            self.assertEqual(path.stat().st_mode & 0o777, 0o755)
        path.write_text("external")
        with self.assertRaisesRegex(ValueError, "changed on disk"):
            studio.save_document(document, "overwrite")
        with self.assertRaisesRegex(ValueError, "changed on disk"):
            studio.save_document(document, "overwrite", self.root / "subdir" / ".." / "example.py")
        self.assertEqual(path.read_text(), "external")

    def test_save_as_and_limits(self):
        path = self.root / "example.html"
        path.write_text("original")
        document = studio.load_document(path)
        target = self.root / "copy.mjs"
        studio.save_document(document, "copy", target)
        self.assertEqual(path.read_text(), "original")
        self.assertEqual(target.read_text(), "copy")
        with self.assertRaisesRegex(ValueError, "extension"):
            studio.save_document(document, "bad", self.root / "copy.pyc")
        with self.assertRaisesRegex(ValueError, "8 MiB"):
            studio.save_document(document, "a" * (studio.MAX_TEXT_BYTES + 1))
        path.write_bytes(b"a" * (studio.MAX_TEXT_BYTES + 1))
        with self.assertRaisesRegex(ValueError, "8 MiB"):
            studio.load_document(path)


if __name__ == "__main__":
    unittest.main()
