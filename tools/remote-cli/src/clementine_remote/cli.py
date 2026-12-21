"""clementine-remote: talk to Clementine's network remote from a terminal."""

from __future__ import annotations

import argparse
import asyncio
import datetime
import socket
import ssl
import sys
import uuid
from collections.abc import Callable, Coroutine
from pathlib import Path
from typing import Any

from . import browse, connection, keys
from .connection import Connection, DisconnectedError, PskSource
from .formats import DEFAULT_FORMATS, describe, parse_format
from .pairings import Pairing, Pairings, config_dir
from .proto import pb
from .renderer import Renderer
from .tlsproxy import TlsProxy


class Args(argparse.Namespace):
    """The parsed command line, with the type of every option."""

    host: str
    port: int
    auth_code: int | None
    clear: bool
    func: Callable[[Args], Coroutine[Any, Any, None]]
    # use
    output_id: str
    # control
    action: str
    # seek
    seconds: int
    # add
    items: list[str]
    play: bool
    # render
    name: str
    id: str | None
    player: str
    format: list[pb.AudioFormat] | None
    fail_format: list[pb.AudioFormat] | None
    max_bitrate: int | None
    gapless: bool
    absolute_urls: bool
    take_over: bool
    # pair
    words: str | None
    link: str | None
    # unpair
    server_id: str | None
    # browse, browse-add
    path: list[str]
    wait: float
    browse_action: str


DEFAULT_HOST = "127.0.0.1"
DEFAULT_PORT = 5500

CONTROLS: dict[str, pb.MsgType] = {
    "play": pb.PLAY,
    "pause": pb.PAUSE,
    "playpause": pb.PLAYPAUSE,
    "stop": pb.STOP,
    "next": pb.NEXT,
    "previous": pb.PREVIOUS,
}


def log(message: str) -> None:
    now = datetime.datetime.now().astimezone().strftime("%H:%M:%S.%f")[:-3]
    print(f"{now} {message}", flush=True)


def renderer_id(explicit: str | None) -> str:
    """A stable id per install, so Clementine recognises us on reconnect."""
    if explicit:
        return explicit
    path = config_dir() / "renderer_id"
    if path.exists():
        return path.read_text().strip()
    path.parent.mkdir(parents=True, exist_ok=True)
    value = str(uuid.uuid4())
    path.write_text(value + "\n")
    return value


def device_psk(secret: bytes) -> PskSource:
    """A new device identity for each handshake, with the device PSK."""
    psk = keys.device_psk(secret)
    return lambda: (keys.device_identity(secret), psk)


def pairing_for(args: Args) -> Pairing | None:
    """The pairing to connect with: the one last used at --host and --port,
    unless --clear."""
    return None if args.clear else Pairings().at(args.host, args.port)


def removed(pairing: Pairing) -> SystemExit:
    """Clementine said, over our own key, that it removed this device."""
    Pairings().remove(pairing.server_id)
    return SystemExit(
        f"Clementine {pairing.server_id} removed this device, so its key is"
        " forgotten. Pair again to use it."
    )


async def open_connection(
    args: Args, renderer: pb.RendererCapabilities | None = None
) -> tuple[Connection, pb.ResponseClementineInfo]:
    """Connects with the device key held for --host and --port, if there is
    one, and otherwise in the clear. Never falls back to the clear for a
    Clementine it's paired with: --clear does that."""
    pairing = pairing_for(args)
    try:
        conn, info = await connection.connect(
            args.host,
            args.port,
            args.auth_code,
            renderer=renderer,
            psk=device_psk(pairing.secret) if pairing else None,
        )
    except DisconnectedError as e:
        if pairing and e.reason == pb.Device_Forgotten:
            raise removed(pairing) from e
        raise SystemExit(str(e)) from e
    except ssl.SSLError as e:
        raise SystemExit(
            f"{args.host}:{args.port} isn't the Clementine this is paired with,"
            f" or it refused our key ({e.reason}). Pair again, or use --clear"
        ) from e
    except OSError as e:
        reason = str(e) or type(e).__name__
        raise SystemExit(f"Can't connect to {args.host}:{args.port}: {reason}") from e
    if pairing and info.server_id and info.server_id != pairing.server_id:
        raise SystemExit(
            f"Clementine answered as {info.server_id}, not {pairing.server_id}"
        )
    return conn, info


def has_rendering(info: pb.ResponseClementineInfo) -> bool:
    return pb.SERVER_FEATURE_RENDERING in info.features


# How long to wait for Clementine to answer a request.
REPLY_TIMEOUT = 5.0


async def wait_for(conn: Connection, msg_type: pb.MsgType) -> pb.Message:
    async def find() -> pb.Message:
        async for msg in conn.messages():
            if msg.type == msg_type:
                return msg
        raise SystemExit("Connection closed")

    try:
        return await asyncio.wait_for(find(), REPLY_TIMEOUT)
    except TimeoutError as e:
        raise SystemExit(f"No {pb.MsgType.Name(msg_type)} from Clementine") from e


def print_outputs(outputs: pb.ResponseOutputs) -> None:
    for output in outputs.outputs:
        marker = "*" if output.state == pb.OUTPUT_STATE_ACTIVE else " "
        print(f"{marker} {output.output_id:38} {output.display_name}")


# Commands ------------------------------------------------------------------


async def cmd_info(args: Args) -> None:
    conn, info = await open_connection(args)
    print(f"version:  {info.version}")
    if info.server_id:
        print(f"server id: {info.server_id}")
    if conn.encrypted:
        group = conn.group or "key exchange group unknown"
        print(f"connection: encrypted, paired ({group})")
    else:
        print("connection: not encrypted")
    print(f"state:    {pb.EngineState.Name(info.state)}")
    print(f"downloads allowed: {info.allow_downloads}")
    features = ", ".join(pb.ServerFeature.Name(f) for f in info.features)
    print(f"features: {features or 'none'}")
    await conn.close()


async def cmd_outputs(args: Args) -> None:
    conn, info = await open_connection(args)
    if not has_rendering(info):
        raise SystemExit("Clementine doesn't allow playing on remote devices")
    await conn.send(pb.Message(type=pb.REQUEST_OUTPUTS))
    msg = await wait_for(conn, pb.OUTPUTS)
    print_outputs(msg.response_outputs)
    await conn.close()


async def cmd_use(args: Args) -> None:
    conn, info = await open_connection(args)
    if not has_rendering(info):
        raise SystemExit("Clementine doesn't allow playing on remote devices")
    await conn.send(
        pb.Message(
            type=pb.SET_OUTPUT,
            request_set_output=pb.RequestSetOutput(output_id=args.output_id),
        )
    )
    msg = await wait_for(conn, pb.OUTPUTS)
    print_outputs(msg.response_outputs)
    await conn.close()


async def cmd_control(args: Args) -> None:
    conn, _ = await open_connection(args)
    await conn.send(pb.Message(type=CONTROLS[args.action]))
    await conn.close()


async def cmd_seek(args: Args) -> None:
    conn, _ = await open_connection(args)
    await conn.send(
        pb.Message(
            type=pb.SET_TRACK_POSITION,
            request_set_track_position=pb.RequestSetTrackPosition(
                position=args.seconds
            ),
        )
    )
    await conn.close()


def to_urls(items: list[str]) -> list[str]:
    """Turns the paths among |items| into file:// URLs."""
    urls: list[str] = []
    for item in items:
        path = Path(item)
        urls.append(path.resolve().as_uri() if path.exists() else item)
    return urls


async def cmd_add(args: Args) -> None:
    conn, _ = await open_connection(args)
    await conn.send(pb.Message(type=pb.REQUEST_PLAYLISTS))
    msg = await wait_for(conn, pb.PLAYLISTS)
    active = [p.id for p in msg.response_playlists.playlist if p.active]
    if not active:
        raise SystemExit("Clementine has no active playlist")

    urls = to_urls(args.items)
    await conn.send(
        pb.Message(
            type=pb.INSERT_URLS,
            request_insert_urls=pb.RequestInsertUrls(
                playlist_id=active[0], urls=urls, play_now=args.play
            ),
        )
    )
    print(f"Added {len(urls)} item(s) to playlist {active[0]}")
    await conn.close()


async def cmd_watch(args: Args) -> None:
    conn, info = await open_connection(args)
    log(f"connected to {info.version}")
    if has_rendering(info):
        await conn.send(pb.Message(type=pb.REQUEST_OUTPUTS))
    async for msg in conn.messages():
        t = msg.type
        if t == pb.CURRENT_METAINFO:
            song = msg.response_current_metadata.song_metadata
            log(f"now playing: {song.artist} - {song.title}")
        elif t in (pb.PLAY, pb.PAUSE, pb.STOP):
            # Clementine reports state changes with these, not
            # ENGINE_STATE_CHANGED.
            log(f"state: {pb.MsgType.Name(t).lower()}")
        elif t == pb.UPDATE_TRACK_POSITION:
            log(f"position: {msg.response_update_track_position.position}s")
        elif t == pb.OUTPUTS:
            active = [
                o.display_name
                for o in msg.response_outputs.outputs
                if o.state == pb.OUTPUT_STATE_ACTIVE
            ]
            log(
                f"outputs: {len(msg.response_outputs.outputs)},"
                f" active: {', '.join(active)}"
            )
        elif t == pb.DISCONNECT:
            log("disconnected")
            return


async def cmd_browse(args: Args) -> None:
    conn, info = await open_connection(args)
    if pb.SERVER_FEATURE_BROWSE not in info.features:
        raise SystemExit("This Clementine can't be browsed")
    try:
        node, response = await browse.browse_path(conn, args.path, args.wait)
    except browse.BrowseError as e:
        raise SystemExit(str(e)) from e
    state = pb.BrowseState.Name(response.state).removeprefix("BROWSE_STATE_")
    where = node.title if node else "Services"
    print(f"{where}: {state.lower()}, {response.total_count} item(s)")
    if response.message:
        print(response.message)
    for child in response.nodes:
        print("  " + browse.describe(child))
    await conn.close()


async def cmd_browse_add(args: Args) -> None:
    conn, info = await open_connection(args)
    if pb.SERVER_FEATURE_BROWSE not in info.features:
        raise SystemExit("This Clementine can't be browsed")
    if not args.path:
        raise SystemExit("Give the path to the node to add")
    try:
        _, parent = await browse.browse_path(conn, args.path[:-1], args.wait)
    except browse.BrowseError as e:
        raise SystemExit(str(e)) from e
    matches = [n for n in parent.nodes if n.title == args.path[-1]]
    if not matches:
        raise SystemExit(f"No {args.path[-1]!r} there")
    result = await browse.add(
        conn, [matches[0].node_id], browse.ACTIONS[args.browse_action]
    )
    print(pb.BrowseAddResult.Name(result).removeprefix("BROWSE_ADD_RESULT_").lower())
    await conn.close()


async def try_pair(
    host: str,
    port: int,
    psk: PskSource,
    name: str,
    replaces: Pairing | None,
) -> tuple[Connection, pb.ResponsePaired]:
    conn = await Connection.open(host, port, psk=psk)
    try:
        paired = await connection.request_pair(
            conn, name, replaces.device_id if replaces else None
        )
    except BaseException:
        await conn.close()
        raise
    return conn, paired


async def cmd_pair(args: Args) -> None:
    store = Pairings()
    expected_id: str | None = None
    if args.link:
        try:
            link = keys.parse_pairing_link(args.link)
        except keys.PairingLinkError as e:
            raise SystemExit(str(e)) from e
        identity, key = keys.LINK_IDENTITY, keys.link_key(link.secret)
        expected_id = link.server_id
        port = args.port or link.port
        hosts = [args.host] if args.host else link.hosts
        replaces = store.by_server_id(link.server_id)
    else:
        assert args.words is not None
        try:
            code = keys.canonical_pairing_code(args.words, keys.pairing_words())
        except keys.PairingCodeError as e:
            raise SystemExit(str(e)) from e
        identity, key = keys.PAIRING_IDENTITY, keys.pairing_key(code)
        port = args.port or DEFAULT_PORT
        hosts = [args.host or DEFAULT_HOST]
        replaces = store.at(hosts[0], port)

    # A link lists every address Clementine listens on: pair with the first
    # that completes the handshake. A wrong host can't answer with the key.
    for host in hosts:
        try:
            conn, paired = await try_pair(
                host, port, lambda: (identity, key), args.name, replaces
            )
        except DisconnectedError as e:
            raise SystemExit(str(e)) from e
        except ssl.SSLError as e:
            log(
                f"{host}:{port}: handshake failed ({e.reason}): a wrong or"
                " expired code, or not that Clementine"
            )
            continue
        except OSError as e:
            log(f"{host}:{port}: can't connect: {e or type(e).__name__}")
            continue
        break
    else:
        raise SystemExit("Couldn't pair")

    if expected_id and paired.server_id != expected_id:
        await conn.close()
        raise SystemExit(
            f"Clementine paired as {paired.server_id}, not the link's"
            f" {expected_id}; not keeping it"
        )
    pairing = store.put(
        paired.server_id,
        paired.device_id,
        paired.device_secret,
        host,
        port,
        conn.group,
    )
    print(f"Paired with Clementine {pairing.server_id} at {host}:{port}")
    print(f"device id: {pairing.device_id}")
    print(f"key exchange group: {pairing.group or 'unknown'}")

    # The connection is now ours, as if made with the device key.
    try:
        _, info = await connection.connect(host, port, conn=conn)
    except ConnectionError as e:
        raise SystemExit(str(e)) from e
    print(f"Connected to Clementine {info.version}")
    await conn.close()


async def cmd_rekey(args: Args) -> None:
    pairing = pairing_for(args)
    if not pairing:
        raise SystemExit(f"Not paired with a Clementine at {args.host}:{args.port}")
    conn = await Connection.open(args.host, args.port, psk=device_psk(pairing.secret))
    try:
        paired = await connection.request_pair(conn, "")
    except DisconnectedError as e:
        if e.reason == pb.Device_Forgotten:
            raise removed(pairing) from e
        raise SystemExit(str(e)) from e
    finally:
        await conn.close()
    if paired.server_id != pairing.server_id or paired.device_id != pairing.device_id:
        raise SystemExit("PAIRED is for a different Clementine or device")
    Pairings().put(
        pairing.server_id,
        pairing.device_id,
        paired.device_secret,
        args.host,
        args.port,
        conn.group,
    )
    # Clementine takes the old secret until the first handshake with the new
    # one, which finishes the re-key.
    conn, _ = await open_connection(args)
    await conn.close()
    print(f"Re-keyed device {pairing.device_id}")


async def cmd_pairings(args: Args) -> None:
    for p in Pairings().all():
        where = f"{p.host}:{p.port}" if p.host else "(no address)"
        print(f"{p.server_id}  {where:24} device {p.device_id}, paired {p.paired_at}")


async def cmd_unpair(args: Args) -> None:
    store = Pairings()
    if args.server_id:
        pairing = store.by_server_id(args.server_id)
    else:
        pairing = store.at(args.host, args.port)
    if not pairing or not store.remove(pairing.server_id):
        raise SystemExit("No such pairing")
    print(
        f"Forgot the key for Clementine {pairing.server_id}. It still lists"
        " this device until it's removed there."
    )


async def cmd_render(args: Args) -> None:
    caps = pb.RendererCapabilities(
        renderer_id=renderer_id(args.id),
        display_name=args.name,
        formats=args.format or [parse_format(f) for f in DEFAULT_FORMATS],
        features=[pb.RENDERER_FEATURE_HTTP_RANGE]
        + ([pb.RENDERER_FEATURE_GAPLESS] if args.gapless else [])
        + ([] if args.absolute_urls else [pb.RENDERER_FEATURE_RELATIVE_URLS]),
    )
    if args.max_bitrate:
        caps.max_bitrate_kbps = args.max_bitrate

    conn, info = await open_connection(args, renderer=caps)
    if not has_rendering(info):
        raise SystemExit(
            "Clementine doesn't allow playing on remote devices; turn on"
            " 'Allow playing on remote devices' in the network remote settings"
        )

    log(
        f"registered as '{caps.display_name}' ({caps.renderer_id})"
        f" accepting {'; '.join(describe(f) for f in caps.formats)}"
    )

    base_url = connection.base_url(args.host, args.port)
    proxy: TlsProxy | None = None
    if conn.encrypted:
        # Media comes inside TLS too, with a device identity of its own on
        # each connection, which the players can't make: they fetch it
        # through a loopback port that does.
        pairing = pairing_for(args)
        assert pairing
        proxy = TlsProxy(args.host, args.port, device_psk(pairing.secret))
        await proxy.start()
        base_url = proxy.base_url
        log(f"fetching media over TLS through {base_url}")

    renderer = Renderer(
        conn,
        args.player,
        args.gapless,
        log,
        args.fail_format,
        base_url=base_url,
    )
    if args.take_over:
        await conn.send(
            pb.Message(
                type=pb.SET_OUTPUT,
                request_set_output=pb.RequestSetOutput(output_id=caps.renderer_id),
            )
        )
    try:
        await renderer.run()
    finally:
        if proxy:
            await proxy.close()


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(prog="clementine-remote", description=__doc__)
    parser.add_argument("--host", help=f"default: {DEFAULT_HOST}")
    parser.add_argument("--port", type=int, help=f"default: {DEFAULT_PORT}")
    parser.add_argument("--auth-code", type=int, help="if Clementine asks for one")
    parser.add_argument(
        "--clear",
        action="store_true",
        help="connect in the clear, even to a Clementine this is paired with",
    )
    sub = parser.add_subparsers(dest="command", required=True)

    p = sub.add_parser(
        "pair",
        help="pair with Clementine, by its pairing code or the link in its QR"
        " code, so that every connection to it is encrypted",
    )
    how = p.add_mutually_exclusive_group(required=True)
    how.add_argument("--words", help="the eight words Clementine shows")
    how.add_argument(
        "--link",
        help="the clementine-remote://pair link in the QR code; tries each of"
        " its hosts unless --host is given",
    )
    p.add_argument(
        "--name",
        default=f"clementine-remote on {socket.gethostname()}",
        help="what Clementine calls this device",
    )
    p.set_defaults(func=cmd_pair)

    sub.add_parser(
        "rekey", help="ask the paired Clementine for a new device secret"
    ).set_defaults(func=cmd_rekey)
    sub.add_parser(
        "pairings", help="list the Clementines this is paired with"
    ).set_defaults(func=cmd_pairings)
    p = sub.add_parser(
        "unpair",
        help="forget the key for the Clementine at --host and --port, or by server id",
    )
    p.add_argument("server_id", nargs="?")
    p.set_defaults(func=cmd_unpair)

    sub.add_parser(
        "info", help="show Clementine's version, state and features"
    ).set_defaults(func=cmd_info)
    sub.add_parser("outputs", help="list where playback can go").set_defaults(
        func=cmd_outputs
    )

    p = sub.add_parser(
        "use", help="move playback to an output ('local' for Clementine)"
    )
    p.add_argument("output_id")
    p.set_defaults(func=cmd_use)

    p = sub.add_parser("control", help="send a playback command")
    p.add_argument("action", choices=sorted(CONTROLS))
    p.set_defaults(func=cmd_control)

    p = sub.add_parser("seek", help="seek the current track")
    p.add_argument("seconds", type=int)
    p.set_defaults(func=cmd_seek)

    p = sub.add_parser("add", help="add files or URLs to the active playlist")
    p.add_argument("items", nargs="+")
    p.add_argument("--play", action="store_true", help="start playing the first one")
    p.set_defaults(func=cmd_add)

    sub.add_parser("watch", help="print what Clementine reports").set_defaults(
        func=cmd_watch
    )

    p = sub.add_parser(
        "browse",
        help="list what's under a path of titles in Clementine's Internet sidebar",
    )
    p.add_argument("path", nargs="*", metavar="TITLE")
    p.add_argument(
        "--wait", type=float, default=browse.DEFAULT_WAIT, help="seconds to wait"
    )
    p.set_defaults(func=cmd_browse)

    p = sub.add_parser(
        "browse-add", help="put the node at a path of titles on the playlist"
    )
    p.add_argument("path", nargs="+", metavar="TITLE")
    p.add_argument(
        "--action",
        dest="browse_action",
        choices=sorted(browse.ACTIONS),
        default="append",
    )
    p.add_argument(
        "--wait", type=float, default=browse.DEFAULT_WAIT, help="seconds to wait"
    )
    p.set_defaults(func=cmd_browse_add)

    p = sub.add_parser("render", help="act as a renderer: Clementine plays through us")
    p.add_argument("--name", default=f"clementine-remote on {socket.gethostname()}")
    p.add_argument("--id", help="renderer id (default: one saved per install)")
    p.add_argument(
        "--player",
        choices=["null", "ffplay"],
        default="ffplay",
        help="null fetches the stream without playing it",
    )
    p.add_argument(
        "--format",
        action="append",
        type=parse_format,
        metavar="FORMAT",
        help="a format we can play, as a MIME type with optional rates= and"
        ' channels= limits, e.g. "audio/flac; rates=44100,48000; channels=2".'
        f" Repeat for more (default: {', '.join(DEFAULT_FORMATS)})",
    )
    p.add_argument(
        "--fail-format",
        action="append",
        type=parse_format,
        metavar="FORMAT",
        help="report an error instead of playing items in this format, as if"
        " the player couldn't decode them; Clementine should retry them"
        " encoded to another format. For testing. Repeat for more",
    )
    p.add_argument("--max-bitrate", type=int, help="in kbps")
    p.add_argument(
        "--gapless",
        action="store_true",
        help="accept preloads and start them without a gap",
    )
    p.add_argument(
        "--absolute-urls",
        action="store_true",
        help="don't resolve paths as render URLs, like the first released"
        " remotes; Clementine then sends URLs with its own address",
    )
    p.add_argument(
        "--take-over",
        action="store_true",
        help="make this renderer the active output straight away",
    )
    p.set_defaults(func=cmd_render)
    return parser


def main(argv: list[str] | None = None) -> None:
    args = build_parser().parse_args(argv, namespace=Args())
    # pair takes its host and port from a link unless they're given.
    if args.func is not cmd_pair:
        args.host = args.host or DEFAULT_HOST
        args.port = args.port or DEFAULT_PORT
    try:
        asyncio.run(args.func(args))
    except KeyboardInterrupt:
        pass
    except BrokenPipeError:
        sys.exit(1)
