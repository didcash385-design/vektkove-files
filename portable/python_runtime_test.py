#!/usr/bin/env python3
from __future__ import annotations

import os
import subprocess
import sys
import tempfile
import uuid
import zipfile
from pathlib import Path

try:
    import pty
except ImportError:
    pty = None


def run_checked(command: list[str], expected_status: int, expected_output: str,
                environment: dict[str, str]) -> subprocess.CompletedProcess[str]:
    result = subprocess.run(command, capture_output=True, text=True, env=environment, check=False)
    if result.returncode != expected_status:
        raise AssertionError(
            f"{command!r} returned {result.returncode}, expected {expected_status}:\n{result.stderr}"
        )
    if expected_output not in result.stdout + result.stderr:
        raise AssertionError(f"{command!r} output did not contain {expected_output!r}")
    return result


def run_confirmed(command: list[str], environment: dict[str, str]) -> subprocess.CompletedProcess[str]:
    if pty is None:
        raise RuntimeError("Interactive approval tests require a pseudo-terminal.")
    master, slave = pty.openpty()
    try:
        process = subprocess.Popen(
            command, stdin=slave, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
            text=True, env=environment,
        )
        os.close(slave)
        slave = -1
        os.write(master, b"y\n")
        stdout, stderr = process.communicate(timeout=180)
        return subprocess.CompletedProcess(command, process.returncode, stdout, stderr)
    finally:
        os.close(master)
        if slave >= 0:
            os.close(slave)


def main() -> None:
    if len(sys.argv) < 2:
        raise SystemExit("Usage: python_runtime_test.py vk-binary [vk-binary ...]")
    with tempfile.TemporaryDirectory(prefix="vektkove-python-test-") as directory:
        root = Path(directory)
        home = root / "home"
        home.mkdir()
        environment = os.environ.copy()
        environment["HOME"] = str(home)
        environment["USERPROFILE"] = str(home)
        environment["VEKTKOVE_PYTHON"] = sys.executable

        script = root / "full_python.py"
        script.write_text(
            "import sys\n"
            "class Greeter:\n"
            "    def greet(self, name):\n"
            "        return f'hello {name}'\n"
            "value = None\n"
            "try:\n"
            "    raise ValueError('handled')\n"
            "except ValueError as error:\n"
            "    value = str(error)\n"
            "print(Greeter().greet(sys.argv[1]), value)\n",
            encoding="utf-8",
        )
        full_example = Path(__file__).resolve().parents[1] / "examples" / "python_full.py"
        for binary in sys.argv[1:]:
            run_checked([binary, "run-python", str(script), "Vektkove"], 0,
                        "hello Vektkove handled", environment)
            run_checked([binary, "run-python", str(full_example)], 0,
                        "Ada:15:3:ok:score must be non-negative", environment)
            run_checked([binary, "install"], 2, "Usage: vk install id", environment)
            run_checked([binary, "install", "0"], 2,
                        "Extra ID must be a positive numeric ID.", environment)

        local_module = root / "local_helper.py"
        local_module.write_text("VALUE = 'local import works'\n", encoding="utf-8")
        local_script = root / "local_import.py"
        local_script.write_text("import local_helper\nprint(local_helper.VALUE)\n", encoding="utf-8")
        run_checked([sys.argv[1], "run-python", str(local_script)], 0,
                    "local import works", environment)

        missing_module = "vektkove_missing_" + uuid.uuid4().hex
        missing_script = root / "missing_import.py"
        missing_script.write_text(f"import {missing_module}\n", encoding="utf-8")
        declined_environment = environment.copy()
        declined_environment["PYTHONUNBUFFERED"] = "1"
        declined = subprocess.run(
            [sys.argv[1], "run-python", str(missing_script)],
            input="n\n", capture_output=True, text=True, env=declined_environment, check=False,
        )
        if declined.returncode == 0:
            raise AssertionError("A missing dependency unexpectedly ran without confirmation.")
        if "Dependency installation cancelled" not in declined.stderr:
            raise AssertionError(f"Missing dependency was not rejected clearly:\n{declined.stderr}")
        if not (home / ".vektkove" / "python-envs").is_dir():
            raise AssertionError("Missing import did not set up its isolated environment.")

        project = root / "requirements-project"
        project.mkdir()
        (project / "requirements.txt").write_text("# intentionally empty\n", encoding="utf-8")
        requirements_script = project / "main.py"
        requirements_script.write_text("print('should not run')\n", encoding="utf-8")
        requirements_result = subprocess.run(
            [sys.argv[1], "run-python", str(requirements_script)],
            input="n\n", capture_output=True, text=True, env=environment, check=False,
        )
        if requirements_result.returncode == 0 or "Dependency installation cancelled" not in requirements_result.stderr:
            raise AssertionError("requirements.txt did not require explicit consent.")
        if "should not run" in requirements_result.stdout:
            raise AssertionError("Python ran after requirements installation was declined.")

        if pty is not None:
            install_project = root / "approved-project"
            install_project.mkdir()
            package_name = "vektkove_local_" + uuid.uuid4().hex[:12]
            wheel_name = package_name + "-1.0.0-py3-none-any.whl"
            wheel = install_project / wheel_name
            distribution = package_name.replace("_", "-")
            metadata_path = f"{package_name}-1.0.0.dist-info"
            with zipfile.ZipFile(wheel, "w") as archive:
                archive.writestr(f"{package_name}/__init__.py", "VALUE = 'isolated install works'\n")
                archive.writestr(
                    f"{metadata_path}/METADATA",
                    f"Metadata-Version: 2.1\nName: {distribution}\nVersion: 1.0.0\n",
                )
                archive.writestr(
                    f"{metadata_path}/WHEEL",
                    "Wheel-Version: 1.0\nGenerator: Vektkove tests\nRoot-Is-Purelib: true\n"
                    "Tag: py3-none-any\n",
                )
                archive.writestr(f"{metadata_path}/RECORD", "")
            (install_project / "requirements.txt").write_text(f"./{wheel_name}\n", encoding="utf-8")
            install_script = install_project / "main.py"
            install_script.write_text(f"import {package_name}\nprint({package_name}.VALUE)\n", encoding="utf-8")
            approved = run_confirmed([sys.argv[1], "run-python", str(install_script)], environment)
            if approved.returncode != 0 or "isolated install works" not in approved.stdout:
                raise AssertionError(f"Confirmed local dependency install failed:\n{approved.stderr}")
            if "Successfully installed" not in approved.stdout + approved.stderr:
                raise AssertionError("The accepted dependency was not installed into the project environment.")

            reused = subprocess.run(
                [sys.argv[1], "run-python", str(install_script)],
                capture_output=True, text=True, env=environment, check=False,
            )
            if reused.returncode != 0 or "isolated install works" not in reused.stdout:
                raise AssertionError(f"Installed project dependency was not reused:\n{reused.stderr}")
            if "Install them in this project's isolated environment?" in reused.stderr:
                raise AssertionError("The runner prompted again for an unchanged requirements file.")
        else:
            print("Skipping approved-install interaction test (no pseudo-terminal available).")

    print("Python runtime tests passed.")


if __name__ == "__main__":
    main()
