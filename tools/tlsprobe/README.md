# TLS capability probe

Finds which TLS 1.3 features each platform's TLS stack really has: post-quantum key exchange
groups, certificate signature algorithms (ML-DSA included), TLS 1.3 external PSKs and the
exporter. Not part of Clementine; nothing here is built by CMake or CI by default.

Every probe uses the same ports, one feature each:

| Port | Case |
|------|------|
| 4400 | baseline: every group, ECDSA certificate; `-www` page shows the client's offer |
| 4401-4408 | one group each: X25519MLKEM768, SecP256r1MLKEM768, SecP384r1MLKEM1024, MLKEM512, MLKEM768, MLKEM1024, X25519, secp256r1 |
| 4409 | the server's default groups |
| 4411-4416 | one certificate type each: ECDSA P-256, RSA-2048, Ed25519, ML-DSA-44/65/87 |
| 4417-4418 | ECDSA and RSA again (Qt: through QSslKey) |
| 4421 | TLS 1.3 external PSK (psk_dhe_ke) |
| 4422 | TLS 1.2 PSK |
| 4423 | TLS 1.3 external PSK, ML-KEM-1024 only |
| 4430 | exporter (label `EXPORTER-clementine-probe`, 32 bytes) |

The PSK is the bytes 0x00..0x1f, identity `clementine`.

- `refserver.sh`: reference server, OpenSSL 3.5 or later (`OPENSSL=` to pick one; the
  Dockerfile uses Ubuntu 26.10's OpenSSL 4). Certificates go in `$OUT/certs`; `CERTS_ONLY=1` makes them and exits.
- `refclient.sh HOST`: reference client for the same cases, to test a server.
- `qt/`: `qtlsprobe CERT_DIR`, the same ports served by Qt's QSslServer.
- `ios/`: Swift package whose tests are Network.framework and URLSession clients. Run on a
  simulator with `xcodebuild test -scheme TLSProbe-Package -destination 'platform=iOS Simulator,...'`;
  set `TLSPROBE_HOST` (passed as `TEST_RUNNER_TLSPROBE_HOST`) for a server elsewhere.

## Media over TLS 1.3 PSK

Checks that downloads and streaming work over the pairing-secret PSK the way the remotes would
do them. `qt/pskproxy LISTEN UPSTREAM` is a Qt PSK server (as Clementine would be) in front of
`media/rangeserver.py DIR PORT` (plain HTTP with Range), serving `media/make-media.sh DIR`'s
tones in Ogg Opus, MP3 and AAC.

- iOS: `MediaProbeTests` (HTTP/1.1 on an NWConnection with the PSK; URLProtocol for URLSession
  downloads, AVAssetResourceLoaderDelegate for AVPlayer). Env: `TLSPROBE_MEDIA_PORT` (8700),
  `TLSPROBE_MEDIA_DIR` (the files, to compare downloads with).
