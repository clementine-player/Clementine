"""Pairing and TLS connections against a stand-in for Clementine's side of the
remote's TLS (see "Encryption" in docs/remote-protocol.md), run in a thread
of its own. The smoke tests do the same against a real Clementine."""

from __future__ import annotations

import asyncio
import os
import ssl
import stat
import struct
import threading
from collections.abc import Iterator
from dataclasses import dataclass, field
from pathlib import Path

import httpx
import pytest

from clementine_remote import cli, keys
from clementine_remote.pairings import Pairings
from clementine_remote.proto import pb
from clementine_remote.tlsproxy import TlsProxy

CODE = "mango-dime-prong-bok-canon-stung-clash-panda"
LINK_SECRET = bytes(range(32))
SERVER_ID = "0b5c2f3e-7a41-4d8e-9c1f-2a6b8d4e0f13"
DEVICE_ID = "c2Ftd3ZpY2UtZGV2aWNlMQ"
MEDIA = b"not really a song"


@dataclass
class FakeClementine:
    """Takes the pairing code and link secret above, and pairs anyone who
    has them with a secret of its own. Answers HTTP inside TLS from paired
    devices with MEDIA."""

    port: int = 0
    secrets: list[bytes] = field(default_factory=list)
    removed: bool = False
    # Every PSK identity a client handshook with, and every message it sent.
    identities: list[str] = field(default_factory=list)
    received: list[pb.Message] = field(default_factory=list)
    _identity: str = ""

    def key_for(self, identity: str | None) -> bytes:
        identity = identity or ""
        self.identities.append(identity)
        self._identity = identity
        if identity == keys.PAIRING_IDENTITY:
            return keys.pairing_key(CODE)
        if identity == keys.LINK_IDENTITY:
            return keys.link_key(LINK_SECRET)
        nonce, _, _tag = identity.removeprefix(keys.DEVICE_PREFIX).partition(".")
        for secret in self.secrets:
            if keys.device_identity(secret, keys.from_base64url(nonce)) == identity:
                return keys.device_psk(secret)
        return b""  # Fails the handshake.

    def context(self) -> ssl.SSLContext:
        context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        context.minimum_version = ssl.TLSVersion.TLSv1_3
        context.set_psk_server_callback(self.key_for)
        return context

    async def send(self, writer: asyncio.StreamWriter, msg: pb.Message) -> None:
        data = msg.SerializeToString()
        writer.write(struct.pack(">I", len(data)) + data)
        await writer.drain()

    async def handle(
        self, reader: asyncio.StreamReader, writer: asyncio.StreamWriter
    ) -> None:
        identity = self._identity
        try:
            first = await reader.readexactly(4)
            if first == b"GET ":
                await reader.readuntil(b"\r\n\r\n")
                writer.write(
                    b"HTTP/1.1 200 OK\r\nConnection: close\r\n"
                    b"Content-Length: %d\r\n\r\n" % len(MEDIA) + MEDIA
                )
                await writer.drain()
                return
            header = first
            while True:
                (length,) = struct.unpack(">I", header)
                msg = pb.Message.FromString(await reader.readexactly(length))
                self.received.append(msg)
                await self.answer(writer, identity, msg)
                header = await reader.readexactly(4)
        except (asyncio.IncompleteReadError, ConnectionError, ssl.SSLError):
            pass
        finally:
            writer.close()

    async def answer(
        self, writer: asyncio.StreamWriter, identity: str, msg: pb.Message
    ) -> None:
        if identity.startswith(keys.DEVICE_PREFIX) and self.removed:
            await self.send(
                writer,
                pb.Message(
                    type=pb.DISCONNECT,
                    response_disconnect=pb.ResponseDisconnect(
                        reason_disconnect=pb.Device_Forgotten
                    ),
                ),
            )
        elif msg.type == pb.REQUEST_PAIR:
            secret = os.urandom(keys.KEY_SIZE)
            self.secrets.append(secret)
            await self.send(
                writer,
                pb.Message(
                    type=pb.PAIRED,
                    response_paired=pb.ResponsePaired(
                        device_id=DEVICE_ID, device_secret=secret, server_id=SERVER_ID
                    ),
                ),
            )
        elif msg.type == pb.CONNECT:
            await self.send(
                writer,
                pb.Message(
                    type=pb.INFO,
                    response_clementine_info=pb.ResponseClementineInfo(
                        version="Fake Clementine",
                        server_id=SERVER_ID,
                        features=[pb.SERVER_FEATURE_TLS_PSK],
                    ),
                ),
            )


@pytest.fixture
def clementine() -> Iterator[FakeClementine]:
    fake = FakeClementine()
    loop = asyncio.new_event_loop()
    started = threading.Event()
    stop = asyncio.Event()

    async def serve() -> None:
        server = await asyncio.start_server(
            fake.handle, "127.0.0.1", 0, ssl=fake.context()
        )
        fake.port = server.sockets[0].getsockname()[1]
        started.set()
        await stop.wait()
        server.close()
        server.close_clients()
        await server.wait_closed()

    thread = threading.Thread(target=loop.run_until_complete, args=(serve(),))
    thread.start()
    started.wait()
    yield fake
    loop.call_soon_threadsafe(stop.set)
    thread.join()
    loop.close()


@pytest.fixture(autouse=True)
def config(tmp_path: Path, monkeypatch: pytest.MonkeyPatch) -> Path:
    monkeypatch.setenv("XDG_CONFIG_HOME", str(tmp_path))
    return tmp_path / "clementine-remote-cli" / "pairings.json"


def run(clementine: FakeClementine, *args: str) -> None:
    cli.main(["--host", "127.0.0.1", "--port", str(clementine.port), *args])


def link(port: int, *hosts: str, server_id: str = SERVER_ID) -> str:
    return (
        "clementine-remote://pair?v=1&"
        + "".join(f"host={h}&" for h in hosts)
        + f"port={port}&id={server_id}&secret={keys.to_base64url(LINK_SECRET)}"
    )


def test_pairing_with_the_words_keeps_the_secret(
    clementine: FakeClementine, config: Path, capsys: pytest.CaptureFixture[str]
) -> None:
    run(clementine, "pair", "--words", "Mango dime prong bok canon stung clash panda")

    assert clementine.identities == [keys.PAIRING_IDENTITY]
    assert [m.type for m in clementine.received] == [
        pb.REQUEST_PAIR,
        pb.CONNECT,
        pb.DISCONNECT,
    ]
    assert clementine.received[0].request_pair.client_name.startswith(
        "clementine-remote on "
    )
    pairing = Pairings().by_server_id(SERVER_ID)
    assert pairing and pairing.device_id == DEVICE_ID
    assert pairing.secret == clementine.secrets[0]
    assert (pairing.host, pairing.port) == ("127.0.0.1", clementine.port)
    assert stat.S_IMODE(config.stat().st_mode) == 0o600
    assert f"Paired with Clementine {SERVER_ID}" in capsys.readouterr().out


def test_paired_connections_use_a_new_device_identity_each_time(
    clementine: FakeClementine, capsys: pytest.CaptureFixture[str]
) -> None:
    run(clementine, "pair", "--words", CODE)
    run(clementine, "info")
    run(clementine, "info")

    devices = clementine.identities[1:]
    assert len(devices) == 2
    assert all(i.startswith(keys.DEVICE_PREFIX) for i in devices)
    assert devices[0] != devices[1]
    assert "connection: encrypted, paired" in capsys.readouterr().out


def test_clear_ignores_the_pairing(clementine: FakeClementine) -> None:
    run(clementine, "pair", "--words", CODE)
    # The fake only speaks TLS, so a connection in the clear goes nowhere.
    with pytest.raises(SystemExit, match=r"Connection closed|Can't connect"):
        run(clementine, "--clear", "info")
    assert len(clementine.identities) == 1


def test_a_link_tries_each_host(clementine: FakeClementine) -> None:
    # Nothing listens on 127.0.0.2, so the second host is the one.
    cli.main(["pair", "--link", link(clementine.port, "127.0.0.2", "127.0.0.1")])

    assert clementine.identities == [keys.LINK_IDENTITY]
    pairing = Pairings().by_server_id(SERVER_ID)
    assert pairing and pairing.host == "127.0.0.1"


def test_a_link_for_another_server_id_is_not_kept(clementine: FakeClementine) -> None:
    with pytest.raises(SystemExit, match="not the link's"):
        cli.main(
            ["pair", "--link", link(clementine.port, "127.0.0.1", server_id="other")]
        )
    assert Pairings().all() == []


def test_a_wrong_code_fails_the_handshake(clementine: FakeClementine) -> None:
    with pytest.raises(SystemExit, match="Couldn't pair"):
        run(clementine, "pair", "--words", "dime " * 8)
    assert Pairings().all() == []


def test_a_word_not_in_the_list_is_refused_before_connecting(
    clementine: FakeClementine,
) -> None:
    with pytest.raises(SystemExit, match="Not a pairing word"):
        run(clementine, "pair", "--words", "mango dime prong bok canon stung clash xyz")
    assert clementine.identities == []


def test_an_unknown_key_says_so(clementine: FakeClementine) -> None:
    run(clementine, "pair", "--words", CODE)
    clementine.secrets.clear()
    # The stand-in closes the connection, which is "can't connect"; Clementine
    # sends an alert, which is "not the Clementine this is paired with".
    with pytest.raises(SystemExit, match="Can't connect"):
        run(clementine, "info")
    # A failed handshake never loses the secret.
    assert Pairings().by_server_id(SERVER_ID)


def test_a_removed_device_forgets_its_secret(clementine: FakeClementine) -> None:
    run(clementine, "pair", "--words", CODE)
    clementine.removed = True
    with pytest.raises(SystemExit, match="removed this device"):
        run(clementine, "info")
    assert Pairings().all() == []


def test_rekeying_keeps_the_new_secret(clementine: FakeClementine) -> None:
    run(clementine, "pair", "--words", CODE)
    run(clementine, "rekey")

    pairing = Pairings().by_server_id(SERVER_ID)
    assert pairing and pairing.secret == clementine.secrets[1]
    # Re-keyed over the old secret's identity, then connected with the new.
    assert len(clementine.identities) == 3
    assert clementine.key_for(clementine.identities[2]) == keys.device_psk(
        clementine.secrets[1]
    )


def test_media_comes_through_the_proxy_inside_tls(clementine: FakeClementine) -> None:
    secret = os.urandom(keys.KEY_SIZE)
    clementine.secrets.append(secret)

    async def fetch() -> bytes:
        proxy = TlsProxy("127.0.0.1", clementine.port, cli.device_psk(secret))
        await proxy.start()
        try:
            async with httpx.AsyncClient() as client:
                first = await client.get(proxy.base_url + "r/1")
                second = await client.get(proxy.base_url + "r/1")
            return first.content + second.content
        finally:
            await proxy.close()

    assert asyncio.run(fetch()) == MEDIA * 2
    assert all(i.startswith(keys.DEVICE_PREFIX) for i in clementine.identities)
