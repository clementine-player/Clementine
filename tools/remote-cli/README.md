# clementine-remote

A command line client for Clementine's network remote. Its main job is to
exercise remote playback (see `docs/design/remote-streaming.md`): it can act
as a **renderer**, so Clementine plays through it instead of the local sound
card, and it can act as a **controller** that lists outputs and moves playback
between them.

It needs [uv](https://docs.astral.sh/uv/), and is part of the repository's uv
project (see "Python tools" in the top-level `README.md`), so `uv run
clementine-remote` works from anywhere in the repository. The protocol's
`.proto` file is read from this repository and compiled, with type stubs, into
`src/clementine_remote/_generated` (not checked in) on first use. It's
recompiled whenever the `.proto` changes.

## Setting up Clementine

In *Settings → Network Remote*, turn on *Use a network remote control* and
*Allow playing on remote devices*. Note the port (5500 by default).

Connect using this machine's LAN address rather than `127.0.0.1`: with *Only
allow connections from the local network* on, Clementine currently refuses
IPv4 localhost when it arrives as `::ffff:127.0.0.1`.

## Examples

```sh
alias cr='uv run clementine-remote --host 192.168.1.10'

cr info                  # version, state and features (look for SERVER_FEATURE_RENDERING)
cr outputs               # where playback can go; * marks the active one

# Be a renderer and take over playback. --player null fetches the stream
# without playing it, which is handy on a machine with no audio.
cr render --player ffplay --take-over

# In another terminal: queue something, then move playback around.
cr add ~/Music/song.flac --play
cr use local             # back to Clementine's own output
cr use <renderer id>     # and back to the renderer
cr control pause
cr seek 60
cr watch                 # print state, position and output changes
```

## Pairing

With encryption on (Clementine started with `--remote-encryption`, while
it's being built), the tool can pair like the phones do, and then talks to
that Clementine only inside TLS 1.3 with its own device key (see
[`docs/remote-protocol.md`](../../docs/remote-protocol.md)). It needs
Python 3.13 or later, for TLS pre-shared keys; uv fetches one if needed.

Pair with the words from *Settings → Network Remote*, or with the link the
QR code there holds (any QR reader shows it):

```sh
cr pair --words "mango dime prong bok canon stung clash panda"
uv run clementine-remote pair --link 'clementine-remote://pair?v=1&host=...'
```

A link has every address Clementine listens on, and `pair` tries each until
one completes the handshake, unless `--host` is given. `--name` sets what
Clementine calls this device.

From then on, every command to that `--host` and `--port` connects inside
TLS with a new device identity, and `info` says so. `render` fetches its
media inside TLS too: ffplay and httpx can't use a pre-shared key, so they
fetch from a loopback port that carries each connection to Clementine over
TLS of its own. (With `--absolute-urls`, Clementine sends its own address
instead, which is fetched in the clear.)

| Command | Effect |
|---|---|
| `pair --words WORDS` / `pair --link LINK` | Pairs, keeps the device secret, and connects with it. |
| `pairings` | Lists the Clementines this is paired with. |
| `rekey` | Asks the paired Clementine for a new device secret, then connects with it, which finishes the re-key. |
| `unpair [SERVER_ID]` | Forgets the secret for `--host`/`--port`, or for a server id. Clementine still lists the device until it's removed there. |
| `--clear` | Connects in the clear even to a Clementine this is paired with, as an unpaired client would. |

The secrets are kept in `~/.config/clementine-remote-cli/pairings.json`,
readable only by you. A failed handshake never deletes one. If Clementine
says it removed this device, the tool forgets its secret.

Python can't say which key exchange group a connection used until 3.15, so
on 3.13 and 3.14 the tool doesn't know whether it should re-key, as the phones
do after pairing over `x25519` alone; run `rekey` to try it.

### Renderer options

| Option | Effect |
|---|---|
| `--player null\|ffplay` | `ffplay` plays the audio. `null` only fetches the stream, logging the HTTP status, type, length and ranges it gets. |
| `--format FORMAT` | A format the renderer accepts; repeat for more. It's a MIME type, optionally with `codecs=`, plus two limits of this tool's own: `rates=` (the sample rates it plays) and `channels=` (the most channels). For example `--format "audio/flac; rates=44100,48000; channels=2"`. `--format audio/mpeg` alone makes Clementine encode everything that isn't MP3. |
| `--fail-format FORMAT` | For testing: refuse items in this format as if the player couldn't decode them. Clementine should retry the item once, encoded to another format the renderer accepts, then skip it if that fails too. `--fail-format audio/flac` exercises the retry; failing every format you accept exercises the skip. |
| `--max-bitrate KBPS` | Asks Clementine to keep streams under this bitrate. |
| `--gapless` | Accepts `RENDER_PRELOAD` and starts the next item without a gap. Only the `null` player uses it. |
| `--absolute-urls` | Doesn't declare `RENDERER_FEATURE_RELATIVE_URLS`, like the first released remotes, so Clementine sends URLs with the address its end of the connection has, rather than a path to fetch from the address this renderer connected to. |
| `--take-over` | Makes this renderer the active output as soon as it connects. |
| `--id`, `--name` | The renderer's id and display name. The id defaults to a UUID saved in `~/.config/clementine-remote-cli/renderer_id`. |

To try the `ffplay` player without sound, set `SDL_AUDIODRIVER=dummy`.

## Development

All the code is fully typed. CI's Python job runs these, from the
repository's root, with the versions of ruff and ty pinned in the top-level
`pyproject.toml`:

```sh
uv run python -m clementine_remote.proto   # generate the protobuf module first
uv run ruff check
uv run ruff format --check
uv run ty check
uv run pytest tools/remote-cli/tests
```

Set `CLEMENTINE_REMOTE_PROTO` to use a `.proto` file from elsewhere.

### Smoke tests

`tests/smoke` runs a real Clementine and plays through the renderer, covering
Direct and Pipeline streaming, retries, gapless preloading, moving playback
between outputs and the checks on media URLs. They're skipped unless
`CLEMENTINE_BINARY` points at a built `clementine`, and need `gst-launch-1.0`
with GStreamer's base, good and bad plugins. CI's Test job runs them.

```sh
CLEMENTINE_BINARY=/path/to/build/clementine uv run pytest tools/remote-cli/tests/smoke -v
```

Each test starts Clementine with a throwaway profile and its own `TMPDIR`, so
it can't touch your library or hand off to a Clementine you're running.
The encryption tests start it with `--remote-encryption` and a device
already paired in its settings, since pairing needs the code its settings
page shows.
