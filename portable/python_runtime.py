#!/usr/bin/env python3
"""Run Python scripts with project-local, consent-based dependency installation."""

from __future__ import annotations

import ast
import hashlib
import importlib.util
import json
import os
import re
import runpy
import shutil
import subprocess
import sys
import tempfile
import urllib.error
import urllib.parse
import urllib.request
import venv
from pathlib import Path


EXTRAS_BASE_URL = (
    "https://raw.githubusercontent.com/didcash385-design/"
    "vektkove-extras/main/"
)
EXTRA_ID_PATTERN = re.compile(r"[1-9][0-9]{0,8}\Z")
VERSION_PATTERN = re.compile(r"[0-9]+\.[0-9]+\.[0-9]+\Z")
EXTRA_PATH_PATTERN = re.compile(r"[A-Za-z0-9._-]+(?:/[A-Za-z0-9._-]+)*\Z")
PACKAGE_PATTERN = re.compile(
    r"[A-Za-z0-9][A-Za-z0-9._-]*(?:(?:===|==|~=|!=|>=|<=|>|<)"
    r"[A-Za-z0-9.*+!-]+)?\Z"
)
EXTRA_MANIFEST_LIMIT = 256 * 1024
EXTRA_FILE_LIMIT = 4 * 1024 * 1024
EXTRA_TOTAL_LIMIT = 10 * 1024 * 1024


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


def download_bytes(url: str, limit: int) -> bytes:
    base = urllib.parse.urlsplit(EXTRAS_BASE_URL)
    parsed = urllib.parse.urlsplit(url)
    if (parsed.scheme != "https" or parsed.netloc != base.netloc or
            not parsed.path.startswith(base.path) or parsed.query or parsed.fragment):
        raise ValueError("Extra files must come from the Vektkove extras registry.")
    request = urllib.request.Request(url, headers={"User-Agent": "Vektkove/2.1.1"})
    with urllib.request.urlopen(request, timeout=30) as response:
        final = urllib.parse.urlsplit(response.geturl())
        if (final.scheme != base.scheme or final.netloc != base.netloc or
                not final.path.startswith(base.path)):
            raise ValueError("The extras registry redirected to an untrusted location.")
        content_length = response.headers.get("Content-Length")
        if content_length is not None:
            try:
                content_length_value = int(content_length)
            except ValueError as error:
                raise ValueError("The extras registry returned an invalid content length.") from error
            if content_length_value > limit:
                raise ValueError("An extras registry file exceeds the size limit.")
        data = response.read(limit + 1)
    if len(data) > limit:
        raise ValueError("An extras registry file exceeds the size limit.")
    return data


def _unique_json_object(pairs: list[tuple[str, object]]) -> dict[str, object]:
    result: dict[str, object] = {}
    for key, value in pairs:
        if key in result:
            raise ValueError(f"Duplicate manifest field: {key}")
        result[key] = value
    return result


def parse_extra_manifest(
    data: bytes, extra_id: str, vektkove_version: str
) -> tuple[list[str], list[tuple[str, str]]]:
    try:
        manifest = json.loads(
            data.decode("utf-8"), object_pairs_hook=_unique_json_object
        )
    except (UnicodeDecodeError, json.JSONDecodeError) as error:
        raise ValueError(f"Invalid extras manifest: {error}") from error
    if not isinstance(manifest, dict):
        raise ValueError("The extras manifest must be a JSON object.")
    if type(manifest.get("schema_version")) is not int or manifest["schema_version"] != 1:
        raise ValueError("Unsupported extras manifest schema version.")
    if manifest.get("id") != extra_id:
        raise ValueError("The extras manifest ID does not match the requested ID.")
    if manifest.get("vektkove_version") != vektkove_version:
        raise ValueError("The extras manifest does not match this Vektkove version.")

    packages_value = manifest.get("python_packages", [])
    if not isinstance(packages_value, list) or any(
        not isinstance(package, str) or not PACKAGE_PATTERN.fullmatch(package)
        for package in packages_value
    ):
        raise ValueError("The extras manifest contains an invalid Python package requirement.")
    packages = list(dict.fromkeys(packages_value))

    files_value = manifest.get("files", [])
    if not isinstance(files_value, list):
        raise ValueError("The extras manifest files field must be a list.")
    files: list[tuple[str, str]] = []
    seen_paths: set[str] = set()
    for entry in files_value:
        if not isinstance(entry, dict):
            raise ValueError("Each extras manifest file entry must be an object.")
        relative_path = entry.get("path")
        digest = entry.get("sha256")
        if (not isinstance(relative_path, str) or len(relative_path) > 240 or
                not EXTRA_PATH_PATTERN.fullmatch(relative_path)):
            raise ValueError("The extras manifest contains an unsafe file path.")
        path_parts = relative_path.split("/")
        reserved_names = {"CON", "PRN", "AUX", "NUL"}
        if any(
            part in {".", ".."} or
            part.split(".", 1)[0].upper() in reserved_names or
            re.fullmatch(r"(?:COM|LPT)[1-9]", part.split(".", 1)[0], re.IGNORECASE)
            for part in path_parts
        ):
            raise ValueError("The extras manifest contains an unsafe file path.")
        if relative_path in seen_paths:
            raise ValueError(f"Duplicate extras file path: {relative_path}")
        if not isinstance(digest, str) or not re.fullmatch(r"[a-fA-F0-9]{64}", digest):
            raise ValueError(f"The extras manifest has an invalid SHA-256 for {relative_path}.")
        seen_paths.add(relative_path)
        files.append((relative_path, digest.lower()))
    if not packages and not files:
        raise ValueError("The extras manifest does not declare any packages or files.")
    return packages, files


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
    add_installed_extra_paths()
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


def installed_extra_paths() -> list[Path]:
    extras_root = Path(sys.prefix) / "vektkove-extras"
    if not extras_root.is_dir():
        return []
    result = []
    for extra_directory in sorted(extras_root.iterdir()):
        if not extra_directory.is_dir():
            continue
        marker = extra_directory / ".vektkove-extra.json"
        if not marker.is_file():
            continue
        try:
            metadata = json.loads(marker.read_text(encoding="utf-8"))
        except (OSError, UnicodeDecodeError, json.JSONDecodeError) as error:
            raise RuntimeError(f"Could not read installed extra metadata at {marker}: {error}") from error
        if not isinstance(metadata, dict):
            raise RuntimeError(f"Installed extra metadata is invalid: {marker}")
        version = metadata.get("vektkove_version")
        if (metadata.get("id") != extra_directory.name or
                not isinstance(version, str) or not VERSION_PATTERN.fullmatch(version)):
            raise RuntimeError(f"Installed extra metadata is invalid: {marker}")
        version_directory = extra_directory / version
        if not version_directory.is_dir():
            raise RuntimeError(f"Installed extra files are missing: {version_directory}")
        result.append(version_directory.resolve())
    return result


def add_installed_extra_paths() -> None:
    for path in reversed(installed_extra_paths()):
        path_string = str(path)
        if path_string not in sys.path:
            sys.path.insert(0, path_string)


def execute(script: Path, arguments: list[str]) -> None:
    sys.argv = [str(script), *arguments]
    add_installed_extra_paths()
    sys.path.insert(0, str(script.parent.resolve()))
    runpy.run_path(str(script), run_name="__main__")


def install_python_packages(python: Path, root: Path, packages: list[str]) -> int:
    if not packages:
        return 0
    print("Installing extra dependencies into the project's isolated Python environment.")
    try:
        result = subprocess.run(
            [str(python), "-m", "pip", "install", "--no-input",
             "--disable-pip-version-check", *packages],
            check=False, cwd=root,
        )
    except OSError as error:
        print(f"Could not run pip in the isolated Python environment: {error}", file=sys.stderr)
        return 1
    if result.returncode:
        print(f"pip exited with status {result.returncode}.", file=sys.stderr)
    return result.returncode


def install_extra(extra_id: str, vektkove_version: str, root: Path) -> int:
    if not EXTRA_ID_PATTERN.fullmatch(extra_id):
        print("Extra ID must be a positive numeric ID.", file=sys.stderr)
        return 2
    if not VERSION_PATTERN.fullmatch(vektkove_version):
        print("Invalid Vektkove version supplied by this CLI.", file=sys.stderr)
        return 2

    encoded_id = urllib.parse.quote(extra_id, safe="")
    encoded_version = urllib.parse.quote(vektkove_version, safe="")
    registry_path = f"{encoded_id}/{encoded_version}/"
    manifest_url = urllib.parse.urljoin(EXTRAS_BASE_URL, registry_path + "manifest.json")
    try:
        manifest_data = download_bytes(manifest_url, EXTRA_MANIFEST_LIMIT)
        packages, files = parse_extra_manifest(manifest_data, extra_id, vektkove_version)
        downloaded: list[tuple[str, bytes]] = []
        total_size = 0
        for relative_path, expected_digest in files:
            file_url = urllib.parse.urljoin(
                EXTRAS_BASE_URL,
                registry_path + urllib.parse.quote(relative_path, safe="/"),
            )
            content = download_bytes(file_url, EXTRA_FILE_LIMIT)
            total_size += len(content)
            if total_size > EXTRA_TOTAL_LIMIT:
                raise ValueError("The extras package exceeds the total size limit.")
            if hashlib.sha256(content).hexdigest() != expected_digest:
                raise ValueError(f"SHA-256 verification failed for extras file {relative_path}.")
            downloaded.append((relative_path, content))
    except (OSError, urllib.error.URLError, ValueError) as error:
        print(f"Could not download or validate extra {extra_id}: {error}", file=sys.stderr)
        return 1

    environment = environment_python(root)
    environment_root = environment.parent.parent
    if not environment.is_file():
        try:
            venv.EnvBuilder(with_pip=True, system_site_packages=True).create(environment_root)
        except (OSError, subprocess.CalledProcessError) as error:
            print(f"Could not create the isolated Python environment: {error}", file=sys.stderr)
            return 1
    package_status = install_python_packages(environment, root, packages)
    if package_status:
        return package_status

    extras_root = environment_root / "vektkove-extras"
    extra_directory = extras_root / extra_id
    try:
        extras_root.mkdir(parents=True, exist_ok=True)
        with tempfile.TemporaryDirectory(prefix=f".{extra_id}-", dir=extras_root) as temporary:
            staged_directory = Path(temporary)
            version_directory = staged_directory / vektkove_version
            for relative_path, content in downloaded:
                destination = version_directory.joinpath(*relative_path.split("/"))
                destination.parent.mkdir(parents=True, exist_ok=True)
                destination.write_bytes(content)
            marker_data = {
                "id": extra_id,
                "vektkove_version": vektkove_version,
                "manifest_sha256": hashlib.sha256(manifest_data).hexdigest(),
            }
            (staged_directory / ".vektkove-extra.json").write_text(
                json.dumps(marker_data, sort_keys=True) + "\n", encoding="utf-8"
            )
            if extra_directory.is_symlink():
                raise ValueError(
                    f"Refusing to overwrite an extra directory symlink: {extra_directory}"
                )
            if extra_directory.exists():
                marker = extra_directory / ".vektkove-extra.json"
                if marker.is_symlink() or not marker.is_file():
                    raise ValueError(
                        f"Refusing to overwrite unmanaged extra directory: {extra_directory}"
                    )
                try:
                    previous_metadata = json.loads(marker.read_text(encoding="utf-8"))
                except (OSError, UnicodeDecodeError, json.JSONDecodeError) as error:
                    raise ValueError(
                        f"Cannot verify existing extra directory {extra_directory}: {error}"
                    ) from error
                if not isinstance(previous_metadata, dict) or previous_metadata.get("id") != extra_id:
                    raise ValueError(
                        f"Refusing to overwrite unmanaged extra directory: {extra_directory}"
                    )
                shutil.rmtree(extra_directory)
            os.replace(staged_directory, extra_directory)
    except (OSError, ValueError) as error:
        print(f"Could not install extra {extra_id}: {error}", file=sys.stderr)
        return 1

    print(f"Installed Vektkove extra {extra_id} for Vektkove {vektkove_version}.")
    return 0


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
    if argv and argv[0] == "--install-extra":
        if len(argv) != 3:
            print("Usage: vk install id", file=sys.stderr)
            return 2
        root = project_root(Path.cwd() / "__vektkove_extra_install__.py")
        return install_extra(argv[1], argv[2], root)
    if len(argv) >= 2 and argv[0] == "--child":
        script = Path(argv[1])
        return run_child(script, argv[2:], project_root(script.resolve()))
    if not argv or argv[0] in {"-h", "--help"}:
        print("Usage: vk run-python file.py [arguments ...]")
        return 0 if argv else 2
    return run(Path(argv[0]), argv[1:])


if __name__ == "__main__":
    raise SystemExit(main(sys.argv[1:]))
