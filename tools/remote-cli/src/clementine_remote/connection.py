"""The remote's wire format: a 4-byte big-endian length, then a Message."""

from __future__ import annotations

import asyncio
import contextlib
import ssl
import struct
from collections.abc import AsyncIterator, Callable

from . import keys
from .proto import pb

# RemoteClient drops anything longer; see ProtocolSniffer.
MAX_MESSAGE = 128 * 1024 * 1024


# Makes the PSK identity and key for each TLS handshake. Called once per
# connection, so a device identity gets a new nonce every time.
PskSource = Callable[[], tuple[str, bytes]]


def tls_context(psk: PskSource) -> ssl.SSLContext:
    """The client side of the remote's TLS: TLS 1.3 with an external PSK and
    (EC)DHE, no certificates. See "TLS parameters" in
    docs/remote-protocol.md. OpenSSL offers psk_dhe_ke only, and, from 3.5,
    key shares for X25519MLKEM768 and x25519; Clementine picks its cipher
    suite, TLS_CHACHA20_POLY1305_SHA256, from OpenSSL's defaults."""
    context = ssl.SSLContext(ssl.PROTOCOL_TLS_CLIENT)
    context.minimum_version = ssl.TLSVersion.TLSv1_3
    context.check_hostname = False
    context.verify_mode = ssl.CERT_NONE
    context.set_psk_client_callback(lambda _hint: psk())
    return context


def tls_group(writer: asyncio.StreamWriter) -> str | None:
    """The key exchange group a TLS connection negotiated, where Python can
    say (3.15 and later)."""
    ssl_object = writer.get_extra_info("ssl_object")
    group = getattr(ssl_object, "group", None)
    return group() if callable(group) else None


class Connection:
    def __init__(
        self, reader: asyncio.StreamReader, writer: asyncio.StreamWriter
    ) -> None:
        self._reader = reader
        self._writer = writer

    @classmethod
    async def open(
        cls,
        host: str,
        port: int,
        local_address: str | None = None,
        psk: PskSource | None = None,
    ) -> Connection:
        """Connects, from |local_address| if it's given, inside TLS with the
        keys from |psk| if it's given."""
        reader, writer = await open_stream(host, port, local_address, psk)
        return cls(reader, writer)

    @property
    def encrypted(self) -> bool:
        return self._writer.get_extra_info("ssl_object") is not None

    @property
    def group(self) -> str | None:
        return tls_group(self._writer)

    async def send(self, msg: pb.Message) -> None:
        data = msg.SerializeToString()
        self._writer.write(struct.pack(">I", len(data)) + data)
        await self._writer.drain()

    async def receive(self) -> pb.Message:
        header = await self._reader.readexactly(4)
        (length,) = struct.unpack(">I", header)
        if length > MAX_MESSAGE:
            raise ConnectionError(f"Message of {length} bytes is too long")
        msg = pb.Message()
        msg.ParseFromString(await self._reader.readexactly(length))
        return msg

    async def messages(self) -> AsyncIterator[pb.Message]:
        try:
            while True:
                yield await self.receive()
        except asyncio.IncompleteReadError:
            return

    async def close(self) -> None:
        with contextlib.suppress(ConnectionError, OSError):
            await self.send(pb.Message(type=pb.DISCONNECT))
        self._writer.close()
        with contextlib.suppress(ConnectionError, OSError):
            await self._writer.wait_closed()


async def open_stream(
    host: str,
    port: int,
    local_address: str | None = None,
    psk: PskSource | None = None,
) -> tuple[asyncio.StreamReader, asyncio.StreamWriter]:
    """A connection to Clementine's port, in the clear or inside TLS."""
    return await asyncio.open_connection(
        host,
        port,
        local_addr=(local_address, 0) if local_address else None,
        ssl=tls_context(psk) if psk else None,
        # No server name indication.
        server_hostname="" if psk else None,
    )


class DisconnectedError(ConnectionError):
    """Clementine sent DISCONNECT, with |reason|."""

    def __init__(self, reason: pb.ReasonDisconnect) -> None:
        super().__init__(
            f"Clementine disconnected us: {pb.ReasonDisconnect.Name(reason)}"
        )
        self.reason = reason


def base_url(host: str, port: int) -> str:
    """The URL render URLs that are only a path are relative to: Clementine's
    remote control port, at the address this end connected to."""
    if ":" in host and not host.startswith("["):
        host = f"[{host}]"
    return f"http://{host}:{port}/"


async def connect(
    host: str,
    port: int,
    auth_code: int | None = None,
    renderer: pb.RendererCapabilities | None = None,
    send_playlist_songs: bool = False,
    local_address: str | None = None,
    psk: PskSource | None = None,
    conn: Connection | None = None,
) -> tuple[Connection, pb.ResponseClementineInfo]:
    """Connects and authenticates, inside TLS with the keys from |psk| if
    it's given, or on |conn| if it's already open. Returns the connection and
    Clementine's INFO."""
    if conn is None:
        conn = await Connection.open(host, port, local_address, psk)
    request = pb.RequestConnect(send_playlist_songs=send_playlist_songs)
    if auth_code is not None:
        request.auth_code = auth_code
    if renderer is not None:
        request.renderer.CopyFrom(renderer)
    await conn.send(pb.Message(type=pb.CONNECT, request_connect=request))

    async for msg in conn.messages():
        if msg.type == pb.INFO:
            return conn, msg.response_clementine_info
        if msg.type == pb.DISCONNECT:
            raise DisconnectedError(msg.response_disconnect.reason_disconnect)
    raise ConnectionError("Connection closed before Clementine replied")


async def request_pair(
    conn: Connection, name: str, replaces_device_id: str | None = None
) -> pb.ResponsePaired:
    """Sends REQUEST_PAIR on a TLS connection: over a pairing code or link it
    pairs, and over a device identity it re-keys. Returns PAIRED, after which
    the connection goes on with CONNECT."""
    request = pb.RequestPair(client_name=name, platform=pb.CLIENT_PLATFORM_UNSPECIFIED)
    if replaces_device_id:
        request.replaces_device_id = replaces_device_id
    await conn.send(pb.Message(type=pb.REQUEST_PAIR, request_pair=request))
    async for msg in conn.messages():
        if msg.type == pb.PAIRED:
            paired = msg.response_paired
            if len(paired.device_secret) != keys.KEY_SIZE:
                raise ConnectionError("PAIRED has no device secret")
            return paired
        if msg.type == pb.DISCONNECT:
            raise DisconnectedError(msg.response_disconnect.reason_disconnect)
    raise ConnectionError("Connection closed before Clementine replied")
