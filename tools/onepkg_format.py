"""Manifest validation and the shared OneStore package wire format."""

from __future__ import annotations

import json
import os
import re
import struct
import tempfile
import time
import uuid
from pathlib import Path
from typing import Any, Iterator

MAGIC = b"ONEPKG1\0"
ENTRY = struct.Struct("<HHI")
CATEGORIES = frozenset(
    ("tools", "game", "dashboard", "sensor", "automation", "social",
     "music", "education", "system", "driver", "demo")
)
TYPES = frozenset(("app", "widget", "driver", "game", "system"))
ARCHES = frozenset(("xtensa", "riscv32", "x86_64"))
ID_PATTERN = re.compile(r"[A-Za-z0-9._-]{1,64}\Z")
VERSION_PATTERN = re.compile(r"(0|[1-9]\d*)\.(0|[1-9]\d*)\.(0|[1-9]\d*)\Z")
PERMISSION_PATTERN = re.compile(r"[a-z0-9_]{1,23}\Z")
MAX_U32 = 2**32 - 1
MAX_U64 = 2**64 - 1


class FormatError(ValueError):
    pass


def _atomic_replace(source: str, output: Path) -> None:
    for attempt in range(10):
        try:
            os.replace(source, output)
            return
        except PermissionError as exc:
            if os.name != "nt" or getattr(exc, "winerror", None) not in (5, 32, 33) or attempt == 9:
                raise
            time.sleep(0.05)


def _object_pairs(pairs: list[tuple[str, Any]]) -> dict[str, Any]:
    result: dict[str, Any] = {}
    for key, value in pairs:
        if key in result:
            raise FormatError(f"duplicate JSON field: {key}")
        result[key] = value
    return result


def _invalid_constant(value: str) -> None:
    raise FormatError(f"invalid JSON number: {value}")


def read_json(path: Path) -> dict[str, Any]:
    try:
        text = path.read_text(encoding="utf-8")
        value = json.loads(
            text, object_pairs_hook=_object_pairs, parse_constant=_invalid_constant
        )
    except (OSError, UnicodeError, json.JSONDecodeError) as exc:
        raise FormatError(f"{path}: {exc}") from exc
    if not isinstance(value, dict):
        raise FormatError(f"{path}: root must be an object")
    return value


def _required(obj: dict[str, Any], key: str) -> Any:
    if key not in obj:
        raise FormatError(f"missing required field: {key}")
    return obj[key]


def _string(value: Any, name: str, max_bytes: int, *, empty: bool = False) -> str:
    if not isinstance(value, str) or (not value and not empty) or "\0" in value:
        raise FormatError(f"{name} must be a {'string' if empty else 'nonempty string'}")
    try:
        length = len(value.encode("utf-8"))
    except UnicodeEncodeError as exc:
        raise FormatError(f"{name} must contain valid Unicode") from exc
    if length > max_bytes:
        raise FormatError(f"{name} exceeds {max_bytes} UTF-8 bytes")
    return value


def _integer(value: Any, name: str, maximum: int) -> int:
    if type(value) is not int or not 0 <= value <= maximum:
        raise FormatError(f"{name} must be an integer between 0 and {maximum}")
    return value


def _id(value: Any, name: str) -> str:
    text = _string(value, name, 64)
    if not ID_PATTERN.fullmatch(text) or not _portable_component(text):
        raise FormatError(f"{name} contains unsafe characters")
    return text


def _portable_component(part: str) -> bool:
    if not part or part.endswith((".", " ")):
        return False
    base = part.split(".", 1)[0].upper()
    return base not in {"CON", "PRN", "AUX", "NUL"} and not re.fullmatch(
        r"(?:COM|LPT)[1-9]", base
    )


def _version(value: Any, name: str, *, constraint: bool = False) -> str:
    text = _string(value, name, 31)
    candidate = text[1:] if constraint and text.startswith("^") else text
    match = VERSION_PATTERN.fullmatch(candidate)
    if match is None or any(int(part) > MAX_U32 for part in match.groups()):
        raise FormatError(f"{name} must be a major.minor.patch version")
    return text


def relative_path(value: Any, name: str = "path") -> str:
    text = _string(value, name, 255)
    if (text.startswith("/") or any(ch in text for ch in "\\:%<>\"|?*") or
            any(ord(ch) < 32 for ch in text) or
            len(text.split("/")) > 16 or
            any(not _portable_component(part) or part.startswith(".")
                for part in text.split("/"))):
        raise FormatError(f"{name} must be a safe relative path")
    return text


def _unique_strings(value: Any, name: str, maximum: int) -> list[str]:
    if not isinstance(value, list) or len(value) > maximum:
        raise FormatError(f"{name} must be an array with at most {maximum} entries")
    if not all(isinstance(item, str) for item in value) or len(set(value)) != len(value):
        raise FormatError(f"{name} must contain unique strings")
    return value


def validate_manifest(manifest: dict[str, Any], *, repository: bool = False) -> None:
    if not isinstance(manifest, dict):
        raise FormatError("manifest must be an object")
    if not repository and "package_sha256" in manifest:
        raise FormatError("package_sha256 is reserved for the repository")
    _id(_required(manifest, "id"), "id")
    _string(_required(manifest, "name"), "name", 128)
    _version(_required(manifest, "version"), "version")
    _integer(_required(manifest, "build"), "build", MAX_U32)
    category = _required(manifest, "category")
    if not isinstance(category, str) or category not in CATEGORIES:
        raise FormatError(f"unknown category: {category!r}")
    kind = _required(manifest, "type")
    if not isinstance(kind, str) or kind not in TYPES:
        raise FormatError(f"unknown type: {kind!r}")
    summary = _string(_required(manifest, "summary"), "summary", 120)
    if len(summary) > 30:
        raise FormatError("summary must contain at most 30 Unicode characters")
    _string(_required(manifest, "description"), "description", 2048, empty=True)
    if "whats_new" in manifest:
        _string(manifest["whats_new"], "whats_new", 512, empty=True)
    publisher = _required(manifest, "publisher")
    if not isinstance(publisher, dict):
        raise FormatError("publisher must be an object")
    _id(_required(publisher, "id"), "publisher.id")
    if "name" in publisher:
        _string(publisher["name"], "publisher.name", 128)
    if repository:
        if type(_required(publisher, "verified")) is not bool:
            raise FormatError("publisher.verified must be a boolean")
    elif "verified" in publisher:
        raise FormatError("publisher.verified is reserved for the repository")
    _integer(_required(manifest, "size"), "size", MAX_U32)
    _version(_required(manifest, "min_sdk"), "min_sdk")
    arches = _unique_strings(_required(manifest, "arch"), "arch", 3)
    if not arches or any(arch not in ARCHES for arch in arches):
        raise FormatError("arch must contain supported architectures")
    permissions = _unique_strings(_required(manifest, "permissions"), "permissions", 16)
    if any(not PERMISSION_PATTERN.fullmatch(item) for item in permissions):
        raise FormatError("permissions contains an invalid permission")
    _integer(_required(manifest, "created"), "created", MAX_U64)
    _integer(_required(manifest, "updated"), "updated", MAX_U64)
    deps = manifest.get("deps", [])
    if not isinstance(deps, list) or len(deps) > 8:
        raise FormatError("deps must be an array with at most 8 entries")
    ids: set[str] = set()
    uuids: set[str] = set()
    for index, dep in enumerate(deps):
        if not isinstance(dep, dict):
            raise FormatError(f"deps[{index}] must be an object")
        ident = _id(_required(dep, "id"), f"deps[{index}].id")
        raw_uuid = _string(_required(dep, "uuid"), f"deps[{index}].uuid", 36)
        try:
            normalized = str(uuid.UUID(raw_uuid))
        except ValueError as exc:
            raise FormatError(f"deps[{index}].uuid is invalid") from exc
        if raw_uuid.lower() != normalized:
            raise FormatError(f"deps[{index}].uuid must use the canonical form")
        _version(_required(dep, "version"), f"deps[{index}].version", constraint=True)
        if "optional" in dep and type(dep["optional"]) is not bool:
            raise FormatError(f"deps[{index}].optional must be a boolean")
        if ident in ids or normalized in uuids:
            raise FormatError("duplicate dependency")
        ids.add(ident)
        uuids.add(normalized)
    assets = manifest.get("assets", {})
    if not isinstance(assets, dict):
        raise FormatError("assets must be an object")
    for key in ("icon", "icon_hi"):
        if key in assets:
            relative_path(assets[key], f"assets.{key}")
    screenshots = assets.get("screenshots", [])
    if not isinstance(screenshots, list) or len(screenshots) > 5:
        raise FormatError("assets.screenshots must contain at most 5 images")
    for index, shot in enumerate(screenshots):
        if not isinstance(shot, dict):
            raise FormatError(f"screenshot {index} must be an object")
        relative_path(_required(shot, "file"), f"screenshot {index}.file")
        if shot.get("w") != 320 or shot.get("h") != 240:
            raise FormatError(f"screenshot {index} must be 320x240")


def _safe_file(root: Path, relative: str, size: int | None = None) -> Path:
    relative_path(relative)
    path = root.joinpath(*relative.split("/"))
    if path.is_symlink() or not path.is_file() or not path.resolve().is_relative_to(root):
        raise FormatError(f"missing or unsafe file: {relative}")
    if size is not None and path.stat().st_size != size:
        raise FormatError(f"{relative} must contain exactly {size} bytes")
    return path


def _validate_assets(root: Path, manifest: dict[str, Any]) -> None:
    assets = manifest.get("assets", {})
    for key, size in (("icon", 32 * 32 * 2), ("icon_hi", 64 * 64 * 2)):
        if key in assets:
            _safe_file(root, assets[key], size)
    for shot in assets.get("screenshots", []):
        _safe_file(root, shot["file"], 320 * 240 * 2)


def _write_entry(output: Any, path: str, data: bytes) -> None:
    encoded = relative_path(path).encode("utf-8")
    if len(data) > MAX_U32:
        raise FormatError(f"{path}: file is too large")
    output.write(ENTRY.pack(len(encoded), 0, len(data)))
    output.write(encoded)
    output.write(b"\0" * (-len(encoded) % 4))
    output.write(data)
    output.write(b"\0" * (-len(data) % 4))


def pack_app(root: Path, output: Path) -> int:
    root = root.resolve(strict=True)
    if not root.is_dir():
        raise FormatError(f"{root} is not a directory")
    manifest = read_json(root / "manifest.json")
    validate_manifest(manifest)
    if manifest["type"] != "driver":
        _safe_file(root, "app.lua")
    _validate_assets(root, manifest)
    files: list[tuple[str, Path]] = []
    for directory, dirs, names in os.walk(root, followlinks=False):
        parent = Path(directory)
        for dirname in dirs:
            if (parent / dirname).is_symlink():
                raise FormatError(f"symbolic link is not allowed: {parent / dirname}")
        dirs[:] = [name for name in dirs if not name.startswith(".") and name != "__pycache__"]
        for name in names:
            path = parent / name
            if name.startswith(".") or name.endswith((".pyc", ".onepkg")):
                continue
            rel = path.relative_to(root).as_posix()
            if rel == "manifest.json":
                continue
            if rel == "data" or rel.startswith("data/"):
                raise FormatError("data/ is reserved for persistent application data")
            _safe_file(root, rel)
            files.append((rel, path))
    files.sort(key=lambda item: item[0])
    encoded_manifest = json.dumps(
        manifest, ensure_ascii=False, sort_keys=True, separators=(",", ":")
    ).encode("utf-8")
    output = output.resolve()
    output.parent.mkdir(parents=True, exist_ok=True)
    temp_name: str | None = None
    try:
        with tempfile.NamedTemporaryFile(dir=output.parent, delete=False) as temp:
            temp_name = temp.name
            temp.write(MAGIC)
            _write_entry(temp, "manifest.json", encoded_manifest)
            for rel, path in files:
                _write_entry(temp, rel, path.read_bytes())
            temp.write(ENTRY.pack(0, 0, 0))
        _atomic_replace(temp_name, output)
        temp_name = None
    finally:
        if temp_name is not None:
            Path(temp_name).unlink(missing_ok=True)
    return output.stat().st_size


def read_package(path: Path) -> Iterator[tuple[str, bytes]]:
    data = path.read_bytes()
    if not data.startswith(MAGIC):
        raise FormatError("invalid package magic")
    offset = len(MAGIC)
    seen: set[str] = set()
    while True:
        if len(data) - offset < ENTRY.size:
            raise FormatError("truncated package entry")
        path_len, reserved, length = ENTRY.unpack_from(data, offset)
        offset += ENTRY.size
        if path_len == 0:
            if not seen or reserved != 0 or length != 0 or offset != len(data):
                raise FormatError("invalid package terminator")
            return
        if reserved != 0 or path_len > 255 or path_len > len(data) - offset:
            raise FormatError("invalid package entry")
        try:
            name = data[offset:offset + path_len].decode("utf-8")
        except UnicodeDecodeError as exc:
            raise FormatError("invalid package path encoding") from exc
        relative_path(name)
        if name in seen or (not seen and name != "manifest.json"):
            raise FormatError("duplicate path or manifest is not first")
        seen.add(name)
        offset += path_len
        padding = -path_len % 4
        if padding > len(data) - offset or any(data[offset:offset + padding]):
            raise FormatError("invalid package path padding")
        offset += padding
        if length > len(data) - offset:
            raise FormatError("truncated package file")
        content = data[offset:offset + length]
        offset += length
        padding = -length % 4
        if padding > len(data) - offset or any(data[offset:offset + padding]):
            raise FormatError("invalid package file padding")
        offset += padding
        yield name, content
