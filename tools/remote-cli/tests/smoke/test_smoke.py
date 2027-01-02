"""Clementine playing through a renderer, end to end."""

from __future__ import annotations

import asyncio
import contextlib
import functools
import json
import socket
from collections.abc import AsyncIterator, Callable, Coroutine
from pathlib import Path
from typing import Any

import httpx
import pytest

from clementine_remote import browse, cli, connection, keys
from clementine_remote.events import Ended, Failed, Loaded, Preloaded, Stopped
from clementine_remote.proto import pb

from .harness import (
    DEVICE_ID,
    DEVICE_SECRET,
    HOST,
    SERVER_ID,
    Clementine,
    Controller,
    TestRenderer,
    decoded_seconds,
    device_psk,
    eventually,
    has_gst_element,
)

# Encoders can pad or trim a little at either end.
LENGTH_TOLERANCE = 0.35


def run_async[**P](
    test: Callable[P, Coroutine[Any, Any, None]],
) -> Callable[P, None]:
    """Lets pytest run an async test without a plugin."""

    @functools.wraps(test)
    def wrapper(*args: P.args, **kwargs: P.kwargs) -> None:
        asyncio.run(test(*args, **kwargs))

    return wrapper


@run_async
async def test_advertises_rendering(clementine: Clementine) -> None:
    async with Controller(clementine.port) as controller:
        assert pb.SERVER_FEATURE_RENDERING in controller.info.features


@run_async
async def test_nothing_changes_without_the_setting(
    clementine_without_streaming: Clementine, music: dict[str, Path]
) -> None:
    port = clementine_without_streaming.port
    async with Controller(port) as controller:
        assert pb.SERVER_FEATURE_RENDERING not in controller.info.features

        # The remote still controls playback on this computer.
        await controller.add(music["long.flac"])
        await controller.wait_for_state(pb.Playing)

        # Output requests are ignored rather than answered.
        await controller.conn.send(pb.Message(type=pb.REQUEST_OUTPUTS))
        await asyncio.sleep(1)
        assert controller.outputs == []

    # Media is still served over HTTP, for Cast devices, but there's none
    # for a renderer.
    with _connect_from(HOST, port) as http:
        http.sendall(b"GET /s/x/1 HTTP/1.1\r\nHost: x\r\n\r\n")
        assert _read_all(http).startswith(b"HTTP/1.1 404 ")


@run_async
async def test_direct_serves_the_file_with_ranges(
    clementine: Clementine, music: dict[str, Path]
) -> None:
    track = music["tone.mp3"]
    async with (
        Controller(clementine.port) as controller,
        TestRenderer(clementine.port) as renderer,
    ):
        await renderer.take_over(controller)
        await controller.add(track)

        item = (await renderer.wait(Loaded)).item
        assert item.mode == pb.STREAM_MODE_DIRECT
        assert item.mime_type == "audio/mpeg"
        assert item.seek_method == pb.SEEK_METHOD_BYTE_RANGE

        response = await renderer.fetched(item.url)
        assert response.status == 200
        assert response.body == track.read_bytes()

        async with renderer.client() as client:
            ranged = await client.get(item.url, headers={"Range": "bytes=100-199"})
        assert ranged.status_code == 206
        assert ranged.content == track.read_bytes()[100:200]

        await renderer.wait(Ended, where=lambda e: e.item_id == item.item_id)
        await controller.wait_for_state(pb.Empty)


@run_async
async def test_a_playlist_file_adds_only_songs_a_remote_may_add(
    clementine: Clementine, music: dict[str, Path], tmp_path: Path
) -> None:
    # A playlist file in the shared folder, naming a file outside it first.
    secret = tmp_path / "secret.flac"
    secret.write_bytes(music["long.flac"].read_bytes())
    track = music["tone.mp3"]
    playlist = track.parent / "mixed.m3u"
    playlist.write_text(f"{secret}\n{track}\n")
    try:
        async with (
            Controller(clementine.port) as controller,
            TestRenderer(clementine.port) as renderer,
        ):
            await renderer.take_over(controller)
            await controller.add(playlist)

            item = (await renderer.wait(Loaded)).item
            assert item.mime_type == "audio/mpeg"
            response = await renderer.fetched(item.url)
            assert response.body == track.read_bytes()
    finally:
        # The music folder is shared by every test.
        playlist.unlink()


@contextlib.asynccontextmanager
async def _port_forward(port: int) -> AsyncIterator[int]:
    """Forwards a new port to |port|, as a router or Docker's -p does, so
    Clementine's end of a connection has a different port from the one the
    client dialled. Yields the new port."""

    async def pipe(reader: asyncio.StreamReader, writer: asyncio.StreamWriter) -> None:
        with contextlib.suppress(ConnectionError):
            while data := await reader.read(65536):
                writer.write(data)
                await writer.drain()
        writer.close()

    async def forward(
        reader: asyncio.StreamReader, writer: asyncio.StreamWriter
    ) -> None:
        to_reader, to_writer = await asyncio.open_connection(HOST, port)
        await asyncio.gather(pipe(reader, to_writer), pipe(to_reader, writer))

    server = await asyncio.start_server(forward, HOST, 0)
    async with server:
        yield server.sockets[0].getsockname()[1]


@run_async
async def test_media_comes_from_where_the_renderer_connected(
    clementine: Clementine, music: dict[str, Path]
) -> None:
    track = music["tone.mp3"]
    async with (
        _port_forward(clementine.port) as forwarded,
        Controller(clementine.port) as controller,
        TestRenderer(forwarded) as renderer,
    ):
        await renderer.take_over(controller)
        await controller.add(track)

        # Clementine sees a connection to its own port, so it sends only the
        # path, and the renderer fetches it through the forwarded port.
        item = (await renderer.wait(Loaded)).item
        assert item.url.startswith("/s/")
        response = await renderer.fetched(item.url)
        assert response.url.startswith(f"http://{HOST}:{forwarded}/s/")
        assert response.status == 200
        assert response.body == track.read_bytes()


@run_async
async def test_renderers_without_relative_urls_get_clementines_address(
    clementine: Clementine, music: dict[str, Path]
) -> None:
    async with (
        _port_forward(clementine.port) as forwarded,
        Controller(clementine.port) as controller,
        TestRenderer(forwarded, relative_urls=False) as renderer,
    ):
        await renderer.take_over(controller)
        await controller.add(music["tone.mp3"])

        # The address of Clementine's end of the connection, not the one the
        # renderer dialled.
        item = (await renderer.wait(Loaded)).item
        assert item.url.startswith(f"http://{HOST}:{clementine.port}/s/")
        assert (await renderer.fetched(item.url)).status == 200


@run_async
async def test_pipeline_encodes_what_the_renderer_cant_play(
    clementine: Clementine, music: dict[str, Path], tmp_path: Path
) -> None:
    async with (
        Controller(clementine.port) as controller,
        TestRenderer(clementine.port, formats=["audio/mpeg"]) as renderer,
    ):
        await renderer.take_over(controller)
        await controller.add(music["tone.flac"])

        item = (await renderer.wait(Loaded)).item
        assert item.mode == pb.STREAM_MODE_PIPELINE
        assert item.mime_type == "audio/mpeg"
        assert item.seek_method == pb.SEEK_METHOD_NEW_URL

        response = await renderer.fetched(item.url)
        assert response.status == 200
        assert response.headers["transfer-encoding"] == "chunked"
        assert decoded_seconds(response.body, tmp_path) == pytest.approx(
            3.0, abs=LENGTH_TOLERANCE
        )

        # Seeking asks for a new stream that starts part way in.
        async with renderer.client() as client:
            later = await client.get(item.url + "?t=1500")
        assert later.status_code == 200
        assert decoded_seconds(later.content, tmp_path) == pytest.approx(
            1.5, abs=LENGTH_TOLERANCE
        )


@run_async
async def test_refused_format_is_retried_encoded(
    clementine: Clementine, music: dict[str, Path], tmp_path: Path
) -> None:
    async with (
        Controller(clementine.port) as controller,
        TestRenderer(clementine.port, fail_formats=["audio/flac"]) as renderer,
    ):
        await renderer.take_over(controller)
        await controller.add(music["tone.flac"])

        first = (await renderer.wait(Loaded)).item
        assert first.mode == pb.STREAM_MODE_DIRECT
        assert first.mime_type == "audio/flac"
        await renderer.wait(Failed, where=lambda e: e.item_id == first.item_id)

        retry = await renderer.wait(Loaded, count=2)
        assert retry.start_ms == 0
        assert retry.item.mode == pb.STREAM_MODE_PIPELINE
        assert retry.item.mime_type != "audio/flac"

        response = await renderer.fetched(retry.item.url)
        assert decoded_seconds(response.body, tmp_path) == pytest.approx(
            3.0, abs=LENGTH_TOLERANCE
        )


@run_async
async def test_track_is_skipped_when_the_retry_fails_too(
    clementine: Clementine, music: dict[str, Path]
) -> None:
    async with (
        Controller(clementine.port) as controller,
        TestRenderer(
            clementine.port, formats=["audio/mpeg"], fail_formats=["audio/mpeg"]
        ) as renderer,
    ):
        await renderer.take_over(controller)
        await controller.add(music["tone.mp3"], music["tone.ogg"])

        # Each track once as it is, once encoded, then Clementine moves on.
        loads = [await renderer.wait(Loaded, count=n) for n in range(1, 5)]
        files = [load.item.song.filename for load in loads]
        assert files[0] == files[1] != files[2] == files[3]
        await controller.wait_for_state(pb.Empty)
        await asyncio.sleep(1)
        assert len(renderer.all(Loaded)) == 4


@run_async
async def test_gapless_preload_is_used_without_a_reload(
    clementine: Clementine, music: dict[str, Path]
) -> None:
    async with (
        Controller(clementine.port) as controller,
        TestRenderer(clementine.port, gapless=True) as renderer,
    ):
        await renderer.take_over(controller)
        await controller.add(music["tone.mp3"], music["tone.ogg"])

        first = (await renderer.wait(Loaded)).item
        second = (await renderer.wait(Preloaded)).item
        await renderer.wait(Ended, where=lambda e: e.item_id == first.item_id)
        await renderer.fetched(second.url)
        await renderer.wait(Ended, where=lambda e: e.item_id == second.item_id)
        assert len(renderer.all(Loaded)) == 1


@pytest.mark.skipif(
    not has_gst_element("fakeaudiosink"),
    reason="needs fakeaudiosink, so local playback keeps time",
)
@run_async
async def test_handing_playback_over_keeps_the_position(
    clementine: Clementine, music: dict[str, Path]
) -> None:
    async with (
        Controller(clementine.port) as controller,
        TestRenderer(clementine.port) as renderer,
    ):
        await renderer.take_over(controller)
        await controller.add(music["long.flac"])
        await renderer.wait(Loaded)
        await asyncio.sleep(2)

        await controller.use("local")
        await renderer.wait(Stopped)
        await asyncio.sleep(2)

        await controller.use(renderer.renderer_id)
        resumed = await renderer.wait(Loaded, count=2)
        # About 4 s in: 2 s on the renderer, then 2 s here.
        assert 3000 <= resumed.start_ms <= 6000
        assert resumed.playing


@run_async
async def test_losing_the_renderer_pauses_here(
    clementine: Clementine, music: dict[str, Path]
) -> None:
    async with Controller(clementine.port) as controller:
        async with TestRenderer(clementine.port) as renderer:
            await renderer.take_over(controller)
            await controller.add(music["long.flac"])
            await renderer.wait(Loaded)
            await controller.wait_for_state(pb.Playing)
            await asyncio.sleep(1)
        # The renderer has disconnected.
        await controller.wait_for_state(pb.Paused)
        assert any(
            o.output_id == "local" and o.state == pb.OUTPUT_STATE_ACTIVE
            for o in controller.outputs
        )


def _connect_from(source: str, port: int) -> socket.socket:
    sock = socket.create_connection((HOST, port), timeout=5, source_address=(source, 0))
    sock.settimeout(5)
    return sock


def _read_all(sock: socket.socket) -> bytes:
    data = b""
    try:
        while chunk := sock.recv(4096):
            data += chunk
    except TimeoutError:
        pass
    return data


@run_async
async def test_media_urls_are_guarded(
    clementine: Clementine, music: dict[str, Path]
) -> None:
    async with (
        Controller(clementine.port) as controller,
        TestRenderer(clementine.port) as renderer,
    ):
        await renderer.take_over(controller)
        await controller.add(music["long.flac"])
        item = (await renderer.wait(Loaded)).item
        # /s/<token>/<item id>
        path = httpx.URL(item.url).path
        token = path.split("/")[2]

        async with renderer.client() as client:
            wrong_token = await client.get(item.url.replace(token, "0" * len(token)))
            assert wrong_token.status_code == 404
            assert (await client.post(item.url)).status_code == 405

        # Only the renderer's own address may fetch its URLs. Anywhere in
        # 127.0.0.0/8 is local on Linux, so 127.0.0.2 is a second client.
        try:
            other = _connect_from("127.0.0.2", clementine.port)
        except OSError:
            pytest.skip("can't connect from 127.0.0.2 here")
        with other:
            other.sendall(f"GET {path} HTTP/1.1\r\nHost: x\r\n\r\n".encode())
            assert _read_all(other).startswith(b"HTTP/1.1 403")

        # A connection that's neither the remote protocol nor HTTP is closed
        # without a reply.
        with _connect_from(HOST, clementine.port) as garbage:
            garbage.sendall(b"\x7fhello\r\n\r\n")
            assert _read_all(garbage) == b""


def _status_line(sock: socket.socket) -> bytes:
    """Reads just the first line of a response, leaving the rest unread."""
    line = b""
    while not line.endswith(b"\r\n"):
        chunk = sock.recv(1)
        if not chunk:
            break
        line += chunk
    return line.strip()


@run_async
async def test_pipelines_per_renderer_are_limited(
    clementine: Clementine, music: dict[str, Path]
) -> None:
    async with (
        Controller(clementine.port) as controller,
        TestRenderer(clementine.port, formats=["audio/mpeg"]) as renderer,
    ):
        await renderer.take_over(controller)
        await controller.add(music["ten-minutes.flac"])
        item = (await renderer.wait(Loaded)).item
        assert item.mode == pb.STREAM_MODE_PIPELINE
        await renderer.fetched(item.url)
        await asyncio.sleep(0.5)

        path = httpx.URL(item.url).path
        request = f"GET {path} HTTP/1.1\r\nHost: x\r\n\r\n".encode()
        held: list[socket.socket] = []
        try:
            statuses = []
            for _ in range(3):
                sock = _connect_from(HOST, clementine.port)
                held.append(sock)
                sock.sendall(request)
                statuses.append(_status_line(sock))
            # Two pipelines at once, and the rest are refused until one ends.
            assert statuses[:2] == [b"HTTP/1.1 200 OK"] * 2
            assert statuses[2] == b"HTTP/1.1 429 Too Many Requests"

            held.pop(0).close()
            await asyncio.sleep(1)
            with _connect_from(HOST, clementine.port) as again:
                again.sendall(request)
                assert _status_line(again) == b"HTTP/1.1 200 OK"
        finally:
            for sock in held:
                sock.close()


@run_async
async def test_start_positions_are_clamped(
    clementine: Clementine, music: dict[str, Path], tmp_path: Path
) -> None:
    async with (
        Controller(clementine.port) as controller,
        TestRenderer(clementine.port, formats=["audio/mpeg"]) as renderer,
    ):
        await renderer.take_over(controller)
        await controller.add(music["tone.flac"])
        item = (await renderer.wait(Loaded)).item

        async with renderer.client() as client:
            for start in ("-5000", "99999999999999999999", "banana"):
                response = await client.get(f"{item.url}?t={start}")
                assert response.status_code == 200, start
                assert decoded_seconds(response.content, tmp_path) == pytest.approx(
                    3.0, abs=LENGTH_TOLERANCE
                ), start
            # Past the end: nothing left to play, but no overflow either.
            past = await client.get(f"{item.url}?t={2**63 - 1}")
            assert past.status_code == 200
            assert len(past.content) < 10_000


@run_async
async def test_a_renderer_id_cant_be_taken_from_another_address(
    clementine: Clementine, music: dict[str, Path]
) -> None:
    try:
        _connect_from("127.0.0.2", clementine.port).close()
    except OSError:
        pytest.skip("can't connect from 127.0.0.2 here")

    async with (
        Controller(clementine.port) as controller,
        TestRenderer(clementine.port, renderer_id="shared") as original,
    ):
        await original.take_over(controller)
        async with TestRenderer(
            clementine.port, renderer_id="shared", local_address="127.0.0.2"
        ) as impostor:
            await asyncio.sleep(1)
            await controller.add(music["tone.mp3"])
            await original.wait(Loaded)
            assert impostor.all(Loaded) == []
            ids = [o.output_id for o in controller.outputs]
            assert ids.count("shared") == 1


@run_async
async def test_oversized_request_heads_are_answered_once(
    clementine: Clementine,
) -> None:
    with _connect_from(HOST, clementine.port) as sock:
        sock.sendall(b"GET /" + b"a" * 3000)
        for _ in range(3):
            await asyncio.sleep(0.2)
            with contextlib.suppress(OSError):
                sock.sendall(b"a" * 3000)
        response = _read_all(sock)
    assert response.count(b"HTTP/1.1 431") == 1


@run_async
async def test_browsing_plays_a_saved_radio_stream(
    clementine_with_radio: Clementine,
) -> None:
    port = clementine_with_radio.port
    async with Controller(port) as controller:
        assert pb.SERVER_FEATURE_BROWSE in controller.info.features

        await _play_saved_radio(port)
        await controller.wait_for_state(pb.Playing)


@run_async
async def test_a_stream_that_sends_nothing_times_out(
    clementine_with_stalled_radio: Clementine,
) -> None:
    clementine = clementine_with_stalled_radio
    async with Controller(clementine.port) as controller:
        await _play_saved_radio(clementine.port)
        await eventually(
            lambda: "Timed out loading" in clementine.log_path.read_text(),
            what="Clementine to give up on the stream",
        )
        assert pb.Playing not in controller.states


async def _play_saved_radio(port: int) -> None:
    """Plays the saved radio stream, through the remote's Browse."""
    # Node ids belong to a connection, so browse on one of its own.
    conn, _ = await connection.connect(HOST, port)
    try:
        services = await browse.browse(conn)
        assert services.state == pb.BROWSE_STATE_READY
        assert "Your radio streams" in [n.title for n in services.nodes]

        node, streams = await browse.browse_path(conn, ["Your radio streams"])
        assert node is not None
        assert node.kind == pb.BROWSE_NODE_KIND_SERVICE
        assert streams.state == pb.BROWSE_STATE_READY
        station = next(n for n in streams.nodes if n.title == "Smoke radio")
        assert station.kind == pb.BROWSE_NODE_KIND_STREAM
        assert station.playability == pb.BROWSE_PLAYABILITY_ADDABLE

        result = await browse.add(
            conn, [station.node_id], pb.BROWSE_ADD_ACTION_PLAY_NOW
        )
        assert result == pb.BROWSE_ADD_RESULT_ADDED
    finally:
        await conn.close()


async def _answer_to_code(port: int, code: int, local_address: str = HOST) -> str:
    """What Clementine answers a CONNECT with |code|: INFO, the disconnect
    reason, or "closed" if it closes the connection without one."""
    conn = await connection.Connection.open(HOST, port, local_address)
    try:
        await conn.send(
            pb.Message(
                type=pb.CONNECT, request_connect=pb.RequestConnect(auth_code=code)
            )
        )
        async for msg in conn.messages():
            if msg.type == pb.INFO:
                return "INFO"
            if msg.type == pb.DISCONNECT:
                return pb.ReasonDisconnect.Name(
                    msg.response_disconnect.reason_disconnect
                )
        return "closed"
    finally:
        await conn.close()


@run_async
async def test_guessing_the_auth_code_is_limited(
    clementine_with_auth_code: Clementine,
) -> None:
    port = clementine_with_auth_code.port
    right = clementine_with_auth_code.auth_code
    assert right is not None

    # A right code resets the count, so mistakes don't add up across visits.
    for _ in range(5):
        assert await _answer_to_code(port, right + 1) == "Wrong_Auth_Code"
    assert await _answer_to_code(port, right) == "INFO"

    for _ in range(5):
        assert await _answer_to_code(port, right + 1) == "Wrong_Auth_Code"
    # The sixth starts a lockout, and says so.
    assert await _answer_to_code(port, right + 1) == "Too_Many_Wrong_Auth_Codes"
    # Locked out: even the right code isn't checked.
    assert await _answer_to_code(port, right) == "Too_Many_Wrong_Auth_Codes"

    # Other addresses can still connect.
    try:
        answer = await _answer_to_code(port, right, local_address="127.0.0.2")
    except OSError:
        pytest.skip("can't connect from 127.0.0.2 here")
    assert answer == "INFO"


# Encryption: the CLI paired with Clementine. Pairing itself needs the code
# Clementine shows, so these start with the device paired already.


def _hold_pairing(
    config_home: Path, port: int, monkeypatch: pytest.MonkeyPatch
) -> Path:
    """Gives the CLI the device secret Clementine was started with."""
    monkeypatch.setenv("XDG_CONFIG_HOME", str(config_home))
    path = config_home / "clementine-remote-cli" / "pairings.json"
    path.parent.mkdir(parents=True)
    entry = {
        "server_id": SERVER_ID,
        "device_id": DEVICE_ID,
        "device_secret": keys.to_base64url(DEVICE_SECRET),
        "host": HOST,
        "port": port,
        "paired_at": "2026-12-01T00:00:00+00:00",
    }
    path.write_text(json.dumps({"pairings": [entry]}))
    return path


def test_the_cli_connects_inside_tls_once_paired(
    clementine_with_paired_device: Clementine,
    tmp_path: Path,
    monkeypatch: pytest.MonkeyPatch,
    capsys: pytest.CaptureFixture[str],
) -> None:
    port = clementine_with_paired_device.port
    _hold_pairing(tmp_path / "config", port, monkeypatch)
    cli.main(["--host", HOST, "--port", str(port), "info"])
    out = capsys.readouterr().out
    assert "connection: encrypted, paired" in out
    assert f"server id: {SERVER_ID}" in out
    assert "SERVER_FEATURE_TLS_PSK" in out

    cli.main(["--host", HOST, "--port", str(port), "--clear", "info"])
    out = capsys.readouterr().out
    assert "connection: not encrypted" in out


def test_rekeying_moves_the_cli_to_a_new_secret(
    clementine_with_paired_device: Clementine,
    tmp_path: Path,
    monkeypatch: pytest.MonkeyPatch,
) -> None:
    port = clementine_with_paired_device.port
    path = _hold_pairing(tmp_path / "config", port, monkeypatch)
    cli.main(["--host", HOST, "--port", str(port), "rekey"])

    secret = json.loads(path.read_text())["pairings"][0]["device_secret"]
    assert keys.from_base64url(secret) != DEVICE_SECRET
    # The new secret works, and the old one doesn't any more.
    cli.main(["--host", HOST, "--port", str(port), "info"])

    async def old_secret() -> None:
        await connection.connect(HOST, port, psk=device_psk(DEVICE_SECRET))

    with pytest.raises(OSError):
        asyncio.run(old_secret())


def test_a_removed_device_is_told_so(
    clementine_that_removed_the_device: Clementine,
    tmp_path: Path,
    monkeypatch: pytest.MonkeyPatch,
) -> None:
    port = clementine_that_removed_the_device.port
    path = _hold_pairing(tmp_path / "config", port, monkeypatch)
    with pytest.raises(SystemExit, match="removed this device"):
        cli.main(["--host", HOST, "--port", str(port), "info"])
    assert json.loads(path.read_text())["pairings"] == []


@run_async
async def test_a_paired_renderer_plays_inside_tls(
    clementine_with_paired_device: Clementine, music: dict[str, Path]
) -> None:
    port = clementine_with_paired_device.port
    track = music["tone.mp3"]
    async with (
        Controller(port) as controller,
        TestRenderer(port, psk=device_psk()) as renderer,
    ):
        await renderer.take_over(controller)
        await controller.add(track)

        item = (await renderer.wait(Loaded)).item
        response = await renderer.fetched(item.url)
        assert response.status == 200
        assert response.body == track.read_bytes()

        async with renderer.client() as client:
            ranged = await client.get(item.url, headers={"Range": "bytes=100-199"})
        assert ranged.status_code == 206
        assert ranged.content == track.read_bytes()[100:200]

        await renderer.wait(Ended, where=lambda e: e.item_id == item.item_id)
