"""Ed25519 signing using an explicitly supplied, externally managed PEM key."""

from __future__ import annotations

from pathlib import Path

from cryptography.hazmat.primitives import serialization
from cryptography.hazmat.primitives.asymmetric.ed25519 import Ed25519PrivateKey

from onepkg_format import FormatError


def load_private_key(path: Path) -> Ed25519PrivateKey:
    try:
        key = serialization.load_pem_private_key(path.read_bytes(), password=None)
    except (OSError, ValueError, TypeError) as exc:
        raise FormatError(f"cannot load unencrypted Ed25519 key {path}: {exc}") from exc
    if not isinstance(key, Ed25519PrivateKey):
        raise FormatError(f"{path} is not an Ed25519 private key")
    return key


def sign_bytes(key_path: Path, data: bytes) -> bytes:
    return load_private_key(key_path).sign(data)
