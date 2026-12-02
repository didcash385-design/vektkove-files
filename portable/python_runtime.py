#!/usr/bin/env python3
"""Run Python scripts with project-local, consent-based dependency installation."""

from __future__ import annotations

import ast
import hashlib
import importlib.util
import os
import runpy
import subprocess
import sys
import venv
from pathlib import Path


PACKAGE_NAMES = {
    "PIL": "Pillow",
    "cv2": "opencv-python",
    "yaml": "PyYAML",
    "sklearn": "scikit-learn",
    "bs4": "beautifulsoup4",
    "Crypto": "pycryptodome",
    "serial": "pyserial",
    "OpenSSL": "pyOpenSSL",
    "dotenv": "python-dotenv",
    "dateutil": "python-dateutil",
    "google.cloud": "google-cloud",
    "google.api_core": "google-api-core",
}


def project_root(script: Path) -> Path:
    for candidate in script.parent.resolve().parents:
        if any((candidate / marker).exists() for marker in
               (".git", "pyproject.toml", "setup.cfg", "setup.py", "requirements.txt")):
            return candidate
    return script.parent.resolve()


def environment_python(root: Path) -> Path:
    identity = f"{root}\0{sys.executable}\0{sys.implementation.cache_tag}\0{sys.version_info[:2]}"
    key = hashlib.sha256(identity.encode("utf-8")).hexdigest()
    base = Path.home() / ".vektkove" / "python-envs" / key
    executable = Path("Scripts/python.exe") if os.name == "nt" else Path("bin/python")
    return base / executable


def imported_modules(script: Path) -> set[str]:
    tree = ast.parse(script.read_text(encoding="utf-8"), filename=str(script))
    result: set[str] = set()
    for node in ast.walk(tree):
        if isinstance(node, ast.Import):
            result.update(alias.name for alias in node.names)
        elif isinstance(node, ast.ImportFrom) and node.level == 0 and node.module:
            result.add(node.module)
    return result


def missing_imports(script: Path) -> list[str]:
    sys.path.insert(0, str(script.parent.resolve()))
    standard_library = getattr(sys, "stdlib_module_names", set())
    missing = []
    for module in sorted(imported_modules(script)):
        top_level = module.split(".", 1)[0]
        if top_level in standard_library or top_level in sys.builtin_module_names:
            continue
        try:
            available = importlib.util.find_spec(module) is not None
        except ModuleNotFoundError:
            available = False
        if not available:
            missing.append(module)
    return missing


def requirements_file(root: Path) -> Path | None:
    candidate = root / "requirements.txt"
    return candidate if candidate.is_file() else None


def requirements_fingerprint(path: Path | None) -> str | None:
    if path is None:
        return None
    return hashlib.sha256(path.read_bytes()).hexdigest()


def confirm_install(packages: list[str], requirements: Path | None) -> bool:
    targets = [PACKAGE_NAMES.get(name, PACKAGE_NAMES.get(name.split(".", 1)[0], name))
               for name in packages]
    if requirements:
        targets.append(str(requirements))
    print("Missing Python dependencies: " + (", ".join(targets) or "(none)"), file=sys.stderr)
    print("Packages may execute third-party code. Install them in this project's isolated environment? [y/N] ",
          end="", file=sys.stderr, flush=True)
    if not sys.stdin.isatty():
        print("\nCannot prompt without an interactive terminal; install dependencies manually and retry.",
              file=sys.stderr)
        return False
    return input().strip().lower() in {"y", "yes"}


def execute(script: Path, arguments: list[str]) -> None:
    sys.argv = [str(script), *arguments]
    sys.path.insert(0, str(script.parent.resolve()))
    runpy.run_path(str(script), run_name="__main__")


def run_child(script: Path, arguments: list[str], root: Path) -> int:
    missing = missing_imports(script)
    requirements = requirements_file(root)
    fingerprint = requirements_fingerprint(requirements)
    marker = Path(sys.prefix) / ".vektkove-requirements.sha256"
    installed_fingerprint = marker.read_text(encoding="ascii").strip() if marker.is_file() else None
    requirements_changed = fingerprint is not None and fingerprint != installed_fingerprint
    if missing or requirements_changed:
        if not confirm_install(missing, requirements):
            print("Dependency installation cancelled.", file=sys.stderr)
            return 1
        if requirements:
            result = subprocess.run(
                [sys.executable, "-m", "pip", "install", "-r", str(requirements)],
                check=False, cwd=root,
            )
            if result.returncode:
                print(f"pip exited with status {result.returncode}.", file=sys.stderr)
                return result.returncode
        if fingerprint is not None:
            marker.write_text(fingerprint, encoding="ascii")
        if requirements:
            missing = missing_imports(script)
        if missing:
            packages = [PACKAGE_NAMES.get(name, PACKAGE_NAMES.get(name.split(".", 1)[0], name))
                        for name in missing]
            result = subprocess.run(
                [sys.executable, "-m", "pip", "install", *packages],
                check=False,
            )
            if result.returncode:
                print(f"pip exited with status {result.returncode}.", file=sys.stderr)
                return result.returncode
    execute(script, arguments)
    return 0


def run(script: Path, arguments: list[str]) -> int:
    if sys.version_info < (3, 8):
        print("Vektkove Python execution requires Python 3.8 or newer.", file=sys.stderr)
        return 1
    script = script.resolve()
    if not script.is_file():
        print(f"Python script not found: {script}", file=sys.stderr)
        return 1
    root = project_root(script)
    environment = environment_python(root)
    requirements = requirements_file(root)
    if environment.is_file():
        command = [str(environment), str(Path(__file__).resolve()), "--child",
                   str(script), *arguments]
        return subprocess.run(command, check=False).returncode

    missing = missing_imports(script)
    if not missing and not requirements:
        execute(script, arguments)
        return 0

    environment_root = environment.parent.parent
    try:
        venv.EnvBuilder(with_pip=True, system_site_packages=True).create(environment_root)
    except (OSError, subprocess.CalledProcessError) as error:
        print(f"Could not create the isolated Python environment: {error}", file=sys.stderr)
        return 1
    command = [str(environment), str(Path(__file__).resolve()), "--child",
               str(script), *arguments]
    return subprocess.run(command, check=False).returncode


def main(argv: list[str]) -> int:
    if len(argv) >= 2 and argv[0] == "--child":
        script = Path(argv[1])
        return run_child(script, argv[2:], project_root(script.resolve()))
    if not argv or argv[0] in {"-h", "--help"}:
        print("Usage: vk run-python file.py [arguments ...]")
        return 0 if argv else 2
    return run(Path(argv[0]), argv[1:])


if __name__ == "__main__":
    raise SystemExit(main(sys.argv[1:]))
