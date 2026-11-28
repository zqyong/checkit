"""Per-device bearer tokens. Only SHA-256 hashes are stored (data/devices.json)."""
from __future__ import annotations

import hashlib
import hmac
import json
import secrets
from dataclasses import asdict, dataclass
from datetime import UTC, datetime
from pathlib import Path


@dataclass
class Device:
    name: str
    token_sha256: str
    created: str
    revoked: bool = False


class DeviceRegistry:
    def __init__(self, path: Path):
        self.path = path

    def _load(self) -> list[Device]:
        if not self.path.exists():
            return []
        return [Device(**d) for d in json.loads(self.path.read_text())]

    def _save(self, devices: list[Device]) -> None:
        self.path.parent.mkdir(parents=True, exist_ok=True)
        tmp = self.path.with_suffix(".tmp")
        tmp.write_text(json.dumps([asdict(d) for d in devices], indent=2))
        tmp.replace(self.path)

    @staticmethod
    def _hash(token: str) -> str:
        return hashlib.sha256(token.encode()).hexdigest()

    def add(self, name: str) -> str:
        """Create a device and return its token (shown once)."""
        devices = self._load()
        if any(d.name == name and not d.revoked for d in devices):
            raise ValueError(f"device {name!r} already exists")
        token = "insp_" + secrets.token_urlsafe(24)
        devices.append(Device(name, self._hash(token), datetime.now(UTC).isoformat()))
        self._save(devices)
        return token

    def revoke(self, name: str) -> bool:
        devices = self._load()
        found = False
        for d in devices:
            if d.name == name and not d.revoked:
                d.revoked = found = True
        self._save(devices)
        return found

    def list(self) -> list[Device]:
        return self._load()

    def authenticate(self, token: str) -> str | None:
        """Return the device name for a valid token, else None (constant-time compare)."""
        digest = self._hash(token)
        for d in self._load():
            if not d.revoked and hmac.compare_digest(d.token_sha256, digest):
                return d.name
        return None
