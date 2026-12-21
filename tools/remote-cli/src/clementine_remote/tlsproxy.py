"""A loopback HTTP port in front of Clementine's TLS, for a renderer paired
with it.

A paired client fetches media inside TLS with its own device PSK (see
"Media" in docs/remote-protocol.md). ffplay and httpx can't do TLS with a
PSK, so the renderer points them at this instead: each connection to it is
carried to Clementine over a TLS connection of its own, with a new device
identity, and bytes pass through unchanged.
"""

from __future__ import annotations

import asyncio
import contextlib

from .connection import PskSource, open_stream

LOOPBACK = "127.0.0.1"


async def _pipe(reader: asyncio.StreamReader, writer: asyncio.StreamWriter) -> None:
    try:
        while data := await reader.read(65536):
            writer.write(data)
            await writer.drain()
    except (ConnectionError, OSError):
        pass


class TlsProxy:
    def __init__(self, host: str, port: int, psk: PskSource) -> None:
        self.host = host
        self.port = port
        self.psk = psk
        self._server: asyncio.Server | None = None

    async def start(self) -> None:
        self._server = await asyncio.start_server(self._handle, LOOPBACK, 0)

    @property
    def base_url(self) -> str:
        """Where render URLs that are only a path are fetched from instead."""
        assert self._server, "start() first"
        port = self._server.sockets[0].getsockname()[1]
        return f"http://{LOOPBACK}:{port}/"

    async def _handle(
        self, reader: asyncio.StreamReader, writer: asyncio.StreamWriter
    ) -> None:
        try:
            up_reader, up_writer = await open_stream(self.host, self.port, psk=self.psk)
        except OSError:
            writer.close()
            return
        # TLS can't be half-closed, so when either side is done, so is the
        # other: HTTP clients don't half-close a request.
        pipes = [
            asyncio.create_task(_pipe(reader, up_writer)),
            asyncio.create_task(_pipe(up_reader, writer)),
        ]
        try:
            await asyncio.wait(pipes, return_when=asyncio.FIRST_COMPLETED)
        finally:
            for pipe in pipes:
                pipe.cancel()
            for w in (up_writer, writer):
                w.close()
                with contextlib.suppress(ConnectionError, OSError):
                    await w.wait_closed()

    async def close(self) -> None:
        if self._server:
            self._server.close()
            await self._server.wait_closed()
