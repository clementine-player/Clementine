"""The pre-shared keys and PSK identities of the remote's TLS, and the pairing
code and link they come from. See "Keys" and "Pairing codes" in
docs/remote-protocol.md.
"""

from __future__ import annotations

import base64
import hashlib
import hmac
import re
import secrets
from dataclasses import dataclass
from pathlib import Path
from urllib.parse import parse_qs, urlsplit

KEY_SIZE = 32
# The nonce and tag in a device identity are each this long.
IDENTITY_PART_SIZE = 16
PAIRING_CODE_WORDS = 8

PAIRING_IDENTITY = "p1"
LINK_IDENTITY = "l1"
DEVICE_PREFIX = "d1:"

DEVICE_PSK_SALT = b"clementine-remote-device-psk-v1"
IDENTITY_KEY_SALT = b"clementine-remote-device-identity-v1"
PAIRING_SALT = b"clementine-remote-pairing-v1"
LINK_SALT = b"clementine-remote-pairing-link-v1"

LINK_SCHEME = "clementine-remote"


def hkdf(salt: bytes, ikm: bytes, length: int = KEY_SIZE) -> bytes:
    """HKDF-SHA256 (RFC 5869), Extract then Expand, with empty info."""
    prk = hmac.digest(salt, ikm, hashlib.sha256)
    okm = b""
    block = b""
    counter = 1
    while len(okm) < length:
        block = hmac.digest(prk, block + bytes([counter]), hashlib.sha256)
        okm += block
        counter += 1
    return okm[:length]


def to_base64url(data: bytes) -> str:
    """Unpadded base64url, as identities and links carry bytes."""
    return base64.urlsafe_b64encode(data).rstrip(b"=").decode("ascii")


def from_base64url(text: str) -> bytes:
    return base64.urlsafe_b64decode(text + "=" * (-len(text) % 4))


def device_psk(secret: bytes) -> bytes:
    return hkdf(DEVICE_PSK_SALT, secret)


def identity_key(secret: bytes) -> bytes:
    return hkdf(IDENTITY_KEY_SALT, secret)


def identity_tag(key: bytes, nonce: bytes) -> bytes:
    return hmac.digest(key, nonce, hashlib.sha256)[:IDENTITY_PART_SIZE]


def device_identity(secret: bytes, nonce: bytes | None = None) -> str:
    """A device identity for |secret|: a new one for each connection, with a
    random nonce unless one is given."""
    if nonce is None:
        nonce = secrets.token_bytes(IDENTITY_PART_SIZE)
    tag = identity_tag(identity_key(secret), nonce)
    return f"{DEVICE_PREFIX}{to_base64url(nonce)}.{to_base64url(tag)}"


def pairing_key(canonical_code: str) -> bytes:
    return hkdf(PAIRING_SALT, canonical_code.encode("utf-8"))


def link_key(link_secret: bytes) -> bytes:
    return hkdf(LINK_SALT, link_secret)


def words_path() -> Path:
    # tools/remote-cli/src/clementine_remote/keys.py -> repository root
    root = Path(__file__).resolve().parents[4]
    return root / "data" / "remote" / "pairingwords.txt"


def pairing_words() -> frozenset[str] | None:
    """The words pairing codes are made of, or None away from the source
    tree."""
    path = words_path()
    if not path.exists():
        return None
    return frozenset(path.read_text(encoding="utf-8").split())


class PairingCodeError(ValueError):
    pass


def canonical_pairing_code(typed: str, words: frozenset[str] | None = None) -> str:
    """|typed| as the code that goes into pairing_key: lower case, one hyphen
    between words. Any run of characters other than ASCII letters separates
    words, and only ASCII letters are lower-cased. Checks each word against
    |words| if it's given."""
    lower = "".join(c.lower() if "A" <= c <= "Z" else c for c in typed)
    found = [w for w in re.split(r"[^a-z]+", lower) if w]
    if len(found) != PAIRING_CODE_WORDS:
        raise PairingCodeError(
            f"A pairing code is {PAIRING_CODE_WORDS} words, not {len(found)}"
        )
    if words is not None:
        unknown = [w for w in found if w not in words]
        if unknown:
            raise PairingCodeError(
                f"Not a pairing word: {', '.join(repr(w) for w in unknown)}"
            )
    return "-".join(found)


@dataclass(frozen=True)
class PairingLink:
    """What a clementine-remote://pair link carries."""

    hosts: list[str]
    port: int
    server_id: str
    secret: bytes


class PairingLinkError(ValueError):
    pass


def parse_pairing_link(link: str) -> PairingLink:
    url = urlsplit(link.strip())
    if url.scheme != LINK_SCHEME or url.netloc != "pair":
        raise PairingLinkError(f"Not a {LINK_SCHEME}://pair link")
    query = parse_qs(url.query)

    def one(name: str) -> str:
        values = query.get(name)
        if not values or len(values) != 1:
            raise PairingLinkError(f"The link needs one {name}=")
        return values[0]

    if one("v") != "1":
        raise PairingLinkError(f"Unknown pairing link version {one('v')}")
    hosts = query.get("host", [])
    if not hosts:
        raise PairingLinkError("The link has no host=")
    try:
        port = int(one("port"))
        secret = from_base64url(one("secret"))
    except ValueError as e:
        raise PairingLinkError(f"Bad port or secret in the link: {e}") from e
    if not 0 < port < 65536 or len(secret) != KEY_SIZE:
        raise PairingLinkError("Bad port or secret in the link")
    return PairingLink(hosts, port, one("id"), secret)
