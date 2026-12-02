#!/usr/bin/env python3
from __future__ import annotations

import hashlib
import importlib.util
import io
import json
import os
import subprocess
import sys
import tempfile
from contextlib import redirect_stderr, redirect_stdout
from pathlib import Path
from unittest import mock


RUNTIME_PATH = Path(__file__).with_name("python_runtime.py").resolve()
SPEC = importlib.util.spec_from_file_location("vektkove_python_runtime", RUNTIME_PATH)
if SPEC is None or SPEC.loader is None:
    raise RuntimeError(f"Could not load {RUNTIME_PATH}")
runtime = importlib.util.module_from_spec(SPEC)
sys.modules[SPEC.name] = runtime
SPEC.loader.exec_module(runtime)


def registry_responses(module_bytes: bytes) -> dict[str, bytes]:
    manifest = {
        "schema_version": 1,
        "id": "1",
        "vektkove_version": "2.1.1",
        "python_packages": [],
        "files": [{
            "path": "vktorch.py",
            "sha256": hashlib.sha256(module_bytes).hexdigest(),
        }],
    }
    base = runtime.EXTRAS_BASE_URL + "1/2.1.1/"
    return {
        base + "manifest.json": json.dumps(manifest).encode("utf-8"),
        base + "vktorch.py": module_bytes,
    }


def test_manifest_validation() -> None:
    module_bytes = b"VALUE = 'verified'\n"
    manifest = {
        "schema_version": 1,
        "id": "1",
        "vektkove_version": "2.1.1",
        "python_packages": ["torch>=2.0"],
        "files": [{
            "path": "vktorch.py",
            "sha256": hashlib.sha256(module_bytes).hexdigest(),
        }],
    }
    packages, files = runtime.parse_extra_manifest(
        json.dumps(manifest).encode("utf-8"), "1", "2.1.1"
    )
    if packages != ["torch>=2.0"] or files != [
        ("vktorch.py", hashlib.sha256(module_bytes).hexdigest())
    ]:
        raise AssertionError("The VKTorch manifest was not parsed as expected.")

    manifest["files"][0]["path"] = "../outside.py"
    try:
        runtime.parse_extra_manifest(json.dumps(manifest).encode("utf-8"), "1", "2.1.1")
    except ValueError as error:
        if "unsafe file path" not in str(error):
            raise
    else:
        raise AssertionError("An extras manifest path traversal was accepted.")


def test_package_install_command() -> None:
    project = Path(tempfile.gettempdir())
    python = Path(sys.executable)
    completed = subprocess.CompletedProcess([], 0)
    with mock.patch.object(runtime.subprocess, "run", return_value=completed) as run:
        with redirect_stdout(io.StringIO()):
            status = runtime.install_python_packages(python, project, ["torch>=2.0"])
    if status != 0:
        raise AssertionError("The package installer returned a failure status.")
    command = run.call_args.args[0]
    if command[:5] != [
        str(python), "-m", "pip", "install", "--no-input"
    ] or command[-1] != "torch>=2.0":
        raise AssertionError(f"Unexpected pip command: {command!r}")


def test_install_and_import() -> None:
    with tempfile.TemporaryDirectory(prefix="vektkove-extra-test-") as directory:
        root = Path(directory)
        project = root / "project"
        home = root / "home"
        project.mkdir()
        home.mkdir()
        module_bytes = b"VALUE = 'extras import works'\n"
        responses = registry_responses(module_bytes)

        def fake_download(url: str, limit: int) -> bytes:
            if url not in responses:
                raise AssertionError(f"Unexpected registry URL: {url}")
            return responses[url]

        with mock.patch.dict(os.environ, {"HOME": str(home), "USERPROFILE": str(home)}):
            with mock.patch.object(Path, "home", return_value=home):
                with mock.patch.object(runtime, "download_bytes", side_effect=fake_download):
                    status = runtime.install_extra("1", "2.1.1", project)
                    environment = runtime.environment_python(project)
        if status != 0:
            raise AssertionError("Installing the test extra failed.")

        script = project / "verify_extra.py"
        script.write_text(
            "import vktorch\nprint(vktorch.VALUE)\n", encoding="utf-8"
        )
        result = subprocess.run(
            [str(environment), str(RUNTIME_PATH), "--child", str(script)],
            capture_output=True, text=True, check=False,
        )
        if result.returncode != 0 or "extras import works" not in result.stdout:
            raise AssertionError(
                f"The installed extra could not be imported:\n{result.stdout}\n{result.stderr}"
            )

        bad_responses = registry_responses(b"VALUE = 'wrong hash'\n")
        bad_responses[runtime.EXTRAS_BASE_URL + "1/2.1.1/manifest.json"] = responses[
            runtime.EXTRAS_BASE_URL + "1/2.1.1/manifest.json"
        ]
        bad_responses[runtime.EXTRAS_BASE_URL + "1/2.1.1/vktorch.py"] = b"tampered\n"
        error_output = io.StringIO()
        with mock.patch.object(
            runtime, "download_bytes", side_effect=lambda url, limit: bad_responses[url]
        ):
            with redirect_stderr(error_output):
                status = runtime.install_extra("1", "2.1.1", project)
        if status == 0:
            raise AssertionError("A file with an invalid SHA-256 was installed.")
        if "SHA-256 verification failed" not in error_output.getvalue():
            raise AssertionError("An invalid extras file hash was not reported.")
        result = subprocess.run(
            [str(environment), str(RUNTIME_PATH), "--child", str(script)],
            capture_output=True, text=True, check=False,
        )
        if result.returncode != 0 or "extras import works" not in result.stdout:
            raise AssertionError("A rejected update damaged the previously installed extra.")


def main() -> None:
    test_manifest_validation()
    test_package_install_command()
    test_install_and_import()
    print("Vektkove extras installation tests passed.")


if __name__ == "__main__":
    main()
