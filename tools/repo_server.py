"""Generate and serve a local, optionally signed OneStore repository."""

from __future__ import annotations

import argparse
import copy
import hashlib
import json
import time
from functools import partial
from http.server import SimpleHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

from onepkg_format import FormatError, pack_app, read_json, validate_manifest
from onepkg_native import _atomic_write


def _encoded_json(value: object) -> bytes:
    return (json.dumps(value, ensure_ascii=False, sort_keys=True,
                       separators=(",", ":")) + "\n").encode("utf-8")


def _write_metadata(path: Path, data: bytes, sign_key: Path | None) -> None:
    signature_path = path.with_name(path.name + ".sig")
    if sign_key is not None:
        from onepkg_sign import sign_bytes
        signature = sign_bytes(sign_key, data)
        _atomic_write(signature_path, signature)
    elif signature_path.exists():
        signature_path.unlink()
    _atomic_write(path, data)


def _verified_ids(path: Path | None) -> set[str]:
    if path is None:
        return set()
    value = read_json(path)
    publishers = value.get("publishers")
    if not isinstance(publishers, list) or not all(isinstance(x, str) for x in publishers):
        raise FormatError("verified publisher file must contain a publishers string array")
    return set(publishers)


def build_repo(root: Path, output: Path, *, sign_key: Path | None = None,
               verified_publishers: Path | None = None) -> int:
    root = root.resolve(strict=True)
    output = output.resolve()
    if not root.is_dir():
        raise FormatError(f"{root} is not a directory")
    if output == root or output.is_relative_to(root) or root.is_relative_to(output):
        raise FormatError("repository output and source directories must not overlap")
    verified = _verified_ids(verified_publishers)
    if verified and sign_key is None:
        raise FormatError("verified publishers require a repository signing key")
    output.mkdir(parents=True, exist_ok=True)
    entries: list[dict[str, object]] = []
    seen: set[str] = set()
    for app_dir in sorted(root.iterdir(), key=lambda p: p.name):
        if not app_dir.is_dir() or app_dir.is_symlink() or not (app_dir / "manifest.json").is_file():
            continue
        source = read_json(app_dir / "manifest.json")
        validate_manifest(source)
        ident = source["id"]
        if ident in seen:
            raise FormatError(f"duplicate application id: {ident}")
        seen.add(ident)
        icon = source.get("assets", {}).get("icon")
        if not isinstance(icon, str):
            raise FormatError(f"{ident}: assets.icon is required for repository listing")
        app_output = output / "apps" / ident
        package = app_output / f"{ident}.onepkg"
        size = pack_app(app_dir, package)
        detail = copy.deepcopy(source)
        detail["publisher"]["verified"] = detail["publisher"]["id"] in verified
        detail["size"] = size
        detail["package_sha256"] = hashlib.sha256(package.read_bytes()).hexdigest()
        validate_manifest(detail, repository=True)
        _write_metadata(app_output / "detail.json", _encoded_json(detail), sign_key)
        icon_path = app_dir.joinpath(*icon.split("/"))
        _atomic_write(output / "icons" / f"{ident}.bin", icon_path.read_bytes())
        entries.append({
            "id": ident,
            "name": detail["name"],
            "version": detail["version"],
            "build": detail["build"],
            "category": detail["category"],
            "type": detail["type"],
            "summary": detail["summary"],
            "size": size,
            "icon": f"icons/{ident}.bin",
            "publisher": {"id": detail["publisher"]["id"],
                          "verified": detail["publisher"]["verified"]},
            "updated": detail["updated"],
            "detail": f"apps/{ident}/detail.json",
        })
    entries.sort(key=lambda item: int(item["updated"]), reverse=True)
    index = {
        "generated": int(time.time()),
        "categories": sorted({str(entry["category"]) for entry in entries}),
        "apps": entries,
    }
    _write_metadata(output / "index.json", _encoded_json(index), sign_key)
    return len(entries)


class _CorsHandler(SimpleHTTPRequestHandler):
    def end_headers(self) -> None:
        self.send_header("Access-Control-Allow-Origin", "*")
        super().end_headers()


def serve(root: Path, output: Path, host: str, port: int, *,
          sign_key: Path | None = None, verified_publishers: Path | None = None) -> None:
    count = build_repo(root, output, sign_key=sign_key, verified_publishers=verified_publishers)
    handler = partial(_CorsHandler, directory=str(output.resolve()))
    with ThreadingHTTPServer((host, port), handler) as server:
        print(f"Serving {count} applications at http://{host}:{server.server_port}", flush=True)
        try:
            server.serve_forever()
        except KeyboardInterrupt:
            print("\nStopping repository server.")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(dest="command", required=True)
    for name in ("pack", "serve"):
        command = sub.add_parser(name)
        command.add_argument("--root", type=Path, default=Path("apps"))
        command.add_argument("--output", type=Path, default=Path("repo"))
        command.add_argument("--sign-key", type=Path)
        command.add_argument("--verified-publishers", type=Path)
        if name == "serve":
            command.add_argument("--host", default="127.0.0.1")
            command.add_argument("--port", type=int, default=8000)
    args = parser.parse_args()
    try:
        if args.command == "pack":
            count = build_repo(args.root, args.output, sign_key=args.sign_key,
                               verified_publishers=args.verified_publishers)
            print(f"Generated repository with {count} applications.")
        else:
            serve(args.root, args.output, args.host, args.port, sign_key=args.sign_key,
                  verified_publishers=args.verified_publishers)
    except (FormatError, OSError) as exc:
        parser.exit(1, f"error: {exc}\n")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
