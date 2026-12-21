"""The device secrets this tool holds, one per Clementine (server id), in
~/.config/clementine-remote-cli/pairings.json. See "Rules for clients" in
docs/remote-protocol.md.
"""

from __future__ import annotations

import datetime
import json
import os
from dataclasses import asdict, dataclass
from pathlib import Path

from . import keys


def config_dir() -> Path:
    base = os.environ.get("XDG_CONFIG_HOME") or Path.home() / ".config"
    return Path(base) / "clementine-remote-cli"


@dataclass
class Pairing:
    server_id: str
    device_id: str
    # In unpadded base64url.
    device_secret: str
    # The address that last worked, so that --host and --port find it.
    host: str
    port: int
    paired_at: str
    # The key exchange group the secret was delivered over, if Python could
    # say: it can from 3.15.
    group: str | None = None

    @property
    def secret(self) -> bytes:
        return keys.from_base64url(self.device_secret)


class Pairings:
    def __init__(self, path: Path | None = None) -> None:
        self.path = path or config_dir() / "pairings.json"
        self._pairings: dict[str, Pairing] = {}
        if self.path.exists():
            data = json.loads(self.path.read_text())
            for entry in data.get("pairings", []):
                pairing = Pairing(**entry)
                self._pairings[pairing.server_id] = pairing

    def all(self) -> list[Pairing]:
        return list(self._pairings.values())

    def by_server_id(self, server_id: str) -> Pairing | None:
        return self._pairings.get(server_id)

    def at(self, host: str, port: int) -> Pairing | None:
        """The pairing last used at |host| and |port|."""
        for pairing in self._pairings.values():
            if pairing.host == host and pairing.port == port:
                return pairing
        return None

    def put(
        self,
        server_id: str,
        device_id: str,
        secret: bytes,
        host: str,
        port: int,
        group: str | None,
    ) -> Pairing:
        """Holds |secret| for |server_id|, replacing any it held. Another
        server id's pairing at the same address is kept: it's a different
        Clementine."""
        pairing = Pairing(
            server_id=server_id,
            device_id=device_id,
            device_secret=keys.to_base64url(secret),
            host=host,
            port=port,
            paired_at=datetime.datetime.now(datetime.UTC).isoformat(timespec="seconds"),
            group=group,
        )
        for other in self._pairings.values():
            if other.host == host and other.port == port:
                # Only one is found at an address: the newest.
                other.host = ""
        self._pairings[server_id] = pairing
        self.save()
        return pairing

    def remove(self, server_id: str) -> bool:
        if self._pairings.pop(server_id, None) is None:
            return False
        self.save()
        return True

    def save(self) -> None:
        self.path.parent.mkdir(parents=True, exist_ok=True)
        data = {"pairings": [asdict(p) for p in self._pairings.values()]}
        # Only this user may read the secrets, from the moment the file exists.
        temp = self.path.with_suffix(".tmp")
        fd = os.open(temp, os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o600)
        with os.fdopen(fd, "w") as f:
            json.dump(data, f, indent=2)
            f.write("\n")
        temp.replace(self.path)
