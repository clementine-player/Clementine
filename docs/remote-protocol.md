# The network remote protocol

Clementine's network remote is how Clementine Remote for Android and iOS, and
other clients, control Clementine, browse its library, stream from it and
keep music from it. This document describes the connection: the port, how
messages are framed, and how connections are encrypted and clients paired.
The messages themselves are defined, with comments, in
[`ext/libclementine-remote/remotecontrolmessages.proto`](../ext/libclementine-remote/remotecontrolmessages.proto).
Streaming to a client is described in
[`design/remote-streaming.md`](design/remote-streaming.md).

## The port

Clementine listens on one TCP port, 5500 by default, and announces it over
Zeroconf as `_clementine._tcp`. Three protocols share it. Clementine tells
them apart by the first byte the client sends, which it peeks at without
reading:

| First byte | Protocol |
| --- | --- |
| `0x00`-`0x08` | The remote protocol, in the clear |
| `0x16` | TLS, described under [Encryption](#encryption) |
| `A`-`Z` | HTTP/1.1, for media, in the clear |

Anything else closes the connection, as does a connection that sends nothing
within 10 seconds. Every protocol here is client-speaks-first.

Inside TLS, Clementine peeks at the first decrypted byte the same way, so the
remote protocol and HTTP both run inside TLS as well. TLS inside TLS isn't
accepted.

### Finding Clementine

With encryption on, the Zeroconf service's TXT record carries `sid`, a tag
of Clementine's server id: the first 12 bytes of HKDF(salt
`clementine-remote-zeroconf-v1`, IKM the server id in UTF-8), in unpadded
base64url (16 characters). A paired client computes the tag for each server
id it holds a secret for, and so finds its Clementine among the services it
sees without connecting to each one. The tag doesn't give the server id
away, so it can't be used to pair or to answer as that Clementine.

The tag is a hint, not proof. Anyone can publish any tag, so a client still
connects with its device identity and trusts only the handshake. A client
that sees no tag, from an older Clementine or one with encryption off, falls
back to the address it last used.

## Framing

Each message is a serialized `cpb.remote.Message`, sent after its length as a
big-endian 32-bit unsigned integer. Until a client is authenticated, a
message may be at most 64 KiB; after that, 64 MiB. Clementine closes the
connection on a longer one.

`Message.version` is the protocol version, 24 for this document. It is
informational: what a server can do is in `ResponseClementineInfo`'s
`ServerFeature` list, and a client must not refuse a server for having a
lower version. A client or server ignores fields and message types it
doesn't know, and older ones read newer `ReasonDisconnect` values as
`Server_Shutdown`.

## Encryption

Connections are encrypted with TLS 1.3, and authenticated by a pre-shared key
(PSK, [RFC 8446 section 2.2](https://www.rfc-editor.org/rfc/rfc8446#section-2.2))
rather than a certificate. Each paired phone has its own 32-byte secret,
which Clementine gives it when it pairs. Because the key is shared and symmetric,
nothing in the authentication depends on public-key cryptography that a
quantum computer could break, and there are no certificates to issue, pin or
renew.

### TLS parameters

- TLS 1.3 only. Clementine refuses earlier versions.
- PSK with (EC)DHE key exchange (`psk_dhe_ke`) only, so that each connection
  has its own keys and recording one doesn't expose the others if a device
  key leaks later. `psk_ke` without a key exchange is refused.
- Key exchange group: `X25519MLKEM768` (hybrid post-quantum), where both sides
  have it. Clementine built against OpenSSL 3.5 or later offers it, as do
  both phones, which bring their own TLS: Bouncy Castle on Android and
  OpenSSL on iOS (Apple's own TLS can't do TLS 1.3 with an external PSK).
  `x25519` is accepted for a Clementine on OpenSSL 3.0 to 3.4, such as
  Ubuntu 22.04 and 24.04 and Debian 12 ship; clients offer key shares for
  both, so such a Clementine moves to the hybrid group as soon as its OpenSSL
  has it. Clementine refuses every other group, and prefers the hybrid group
  where it has both.
- Cipher suite: `TLS_CHACHA20_POLY1305_SHA256` only. It hashes with
  SHA-256, which every PSK here is used with, and is quick on phones without
  AES instructions and in Bouncy Castle's Java code.
- No certificates, no server name indication, and no ALPN.
- No session resumption and no early data: every connection is a full
  handshake with one of the external PSKs below. Clementine doesn't resume
  sessions, and refuses a connection whose handshake named none of its keys.
  It does send session tickets, as OpenSSL does in TLS 1.3 even with tickets
  turned off, and Qt can't stop it; they can't be resumed from. Clients
  ignore any session ticket.

### Keys

All keys are 32 bytes. HKDF is HKDF-SHA256
([RFC 5869](https://www.rfc-editor.org/rfc/rfc5869)), Extract then Expand,
with empty info and 32 bytes of output. HMAC is HMAC-SHA256.

When a client pairs, Clementine gives it a **device secret**: 32 random
bytes that only the two of them know. Nothing uses the secret directly. Each
use has its own key, derived from it with its own salt:

| Key | Derived as | Used for |
| --- | --- | --- |
| Device PSK | HKDF(salt `clementine-remote-device-psk-v1`, IKM the device secret) | The TLS PSK on every connection by a paired client |
| Identity key | HKDF(salt `clementine-remote-device-identity-v1`, IKM the device secret) | Making the client's PSK identity, below |
| Push key | HKDF(salt `clementine-remote-device-push-v1`, IKM the device secret) | Sealing what a push says, in [Waking a phone](#waking-a-phone) |
| Pairing PSK | HKDF(salt `clementine-remote-pairing-v1`, IKM the pairing code) | The TLS PSK while a new client pairs with the words |
| Link PSK | HKDF(salt `clementine-remote-pairing-link-v1`, IKM the link secret) | The TLS PSK while a new client pairs from the QR code |

Any later key gets a salt of its own too, so it never shares a key with TLS.

A client sends one of three kinds of PSK identity, as ASCII:

- `p1`, two bytes, while it pairs with the words.
- `l1`, two bytes, while it pairs from the QR code's link.
- `d1:`, then a nonce, a `.` and a tag, on every other connection. The nonce
  is 16 random bytes, new for each connection. The tag is the first 16 bytes
  of HMAC(identity key, nonce). Both are in unpadded base64url, 22 characters
  each, so the identity is 48 characters.

The identity changes on every connection, so someone watching the network
can't recognise a phone by it, at home or anywhere else. Clementine finds
the client by computing the tag with each paired client's identity key, in
constant time, and then uses that client's device PSK. An identity that
matches no client fails the handshake.

The roles are fixed: the phone is always the TLS client and Clementine the
server, which is what keeps a PSK from being reflected back at its owner.
Anything in future where Clementine starts a connection uses keys of its
own.

#### Device secrets

A client that connects with its device PSK is authenticated by the handshake
alone. It still sends `CONNECT` first, as it does in the clear, but
Clementine doesn't check `auth_code`.

`PAIRED` also carries a device id: 16 random bytes in unpadded base64url,
which name the client's record in Clementine. It never goes on the wire
again, except as `RequestPair.replaces_device_id`.

When a user removes a client from Clementine's paired devices, Clementine
keeps its record for a year, marked removed, and drops it from the list. A
removed client's handshake still completes, and Clementine answers its first
message with `DISCONNECT` and `Device_Forgotten`; one that is connected when
it's removed gets the same before Clementine closes. That message arrives
inside TLS, so the client can trust it: it forgets its secret and tells the
user that this Clementine removed it, rather than that it can't be sure who
it's talking to. After a year Clementine deletes the record, and the client
sees an ordinary failed handshake. Pairing again with `replaces_device_id`
deletes a removed record at once.

#### Re-keying and new algorithms

A paired client can ask for a new device secret by sending `REQUEST_PAIR`
over its device PSK, instead of `CONNECT`. Clementine answers with `PAIRED`
carrying a new secret for the same device id. It keeps taking the old secret
until the first handshake that uses the new one, so a connection that drops
in between loses nothing.

A client re-keys when the secret it holds was delivered over a key exchange
weaker than the one it can use now: for example, it paired over `x25519`
because one side lacked `X25519MLKEM768`, and a later connection negotiates
`X25519MLKEM768`. Someone who recorded the pairing and later breaks `x25519`
then has a secret that no longer works. The client keeps a note, beside the
secret, of the group it was delivered over.

The same mechanism carries changes of algorithm. A new kind of identity
(`d2:`, say) with new derivations, groups or cipher suites is announced with
a new `ServerFeature`. A client that supports it connects once with its
current identity, re-keys, and uses the new kind from then on. Clementine
keeps taking the old kind for clients that haven't moved.

#### Pairing codes

Clementine offers two ways to pair at once: a QR code with a **link
secret**, 32 random bytes, and a **pairing code** of words to type when the
camera can't be used. Pairing with either uses both up.

The pairing code is eight words chosen at random, uniformly, with the
system's secure random number generator, from EFF's short wordlist 1
([EFF dice-generated passphrases](https://www.eff.org/dice)) without
`yo-yo`, the one word with a hyphen: 1,295 words of three to five letters,
so about 82 bits. The list Clementine uses is
[`data/remote/pairingwords.txt`](../data/remote/pairingwords.txt).

Its canonical form, which goes into HKDF, is the words in lower case joined
by single hyphens, such as `mango-dime-prong-bok-canon-stung-clash-panda`. A
client that lets the user type the code trims it, treats any run of
characters other than ASCII letters as a separator, lower-cases ASCII
letters only (never by the locale's rules), and accepts exactly eight words
from the list. It says so before connecting if a word isn't in the list.

Clementine shows the code in its Network Remote settings, both as words and
inside a QR code, as the link

    clementine-remote://pair?v=1&host=<address>&host=<address>&port=<port>&id=<server id>&secret=<link secret>

with each value percent-encoded, and the link secret in unpadded base64url
(43 characters). Phones register the scheme, so the system camera opens it.
Parameters a client doesn't know are ignored. An IPv6 address is written
without brackets or a zone. A client pairs from the link with the `l1`
identity and the link PSK, so a scanned code carries 256 bits rather than
the words' 82.

The parameters, not the scheme, are the link. A later Clementine may put the
same query on an `https` link to a domain the project controls, which the
phones verify as theirs (Universal Links, Android App Links), so no other
app can take it. Clients read `v=1` links whichever way they arrive.

`host` appears once for each address Clementine listens on, up to four, most
likely first, and then once more with the machine's `.local` name. A client
tries them in that order and pairs with the first that completes the
handshake. A wrong host can't answer with the right key, so trying it does
no harm. After pairing, the client keeps the address that worked, and finds
Clementine again by its server id when that address changes.

A code and link secret are used once: Clementine stops taking them when it
writes `PAIRED`. It makes new ones each time it shows the pairing page and
after a client pairs. It stops taking them after 10 minutes.

A handshake with `p1` or `l1` that fails is what a wrong code gives. After 5
of them from one address within a minute, Clementine fails pairing
handshakes from that address until a minute has passed since the first of
them, without counting those, so one address can guess a code at most 50
times in its life. Wrong codes don't end the code, and one device's guesses
don't hold up another's pairing.

Anyone who can see the network sees the PSK binder in the clear ClientHello,
which lets them check guesses of the code offline. That only helps them if
they find the code within its 10 minutes and are in the middle of that same
pairing, since the key exchange still protects the device secret sent inside
it. At 82 bits that isn't practical, which is why the code is this long:
there is no password-authenticated key exchange (PAKE) here to make a short
code safe. A link secret is out of reach of guessing.

#### Moving existing phones

Clients that used Clementine before encryption, with the auth code or with
none, have no device secret, and pair once like a new client. There is no
way to move them over without the code: anything a client could prove
without it, anyone else on the network could prove too.

While Clementine accepts clear connections, such a client keeps working in
the clear. When it connects in the foreground and `INFO` lists
`SERVER_FEATURE_TLS_PSK`, it offers to pair, by scanning the QR code or
typing the words. After that it uses its device secret.

### Connection states

| Connection | Authenticated when | Before that |
| --- | --- | --- |
| Clear | `CONNECT` is accepted, with the auth code if one is set | 64 KiB limit; Clementine sends only `DISCONNECT` |
| TLS, device identity | The handshake completes | Not applicable |
| TLS, `p1` or `l1` | `REQUEST_PAIR` is accepted and `PAIRED` written | 64 KiB limit; Clementine sends only `PAIRED` or `DISCONNECT` |
| TLS, removed device | Never | Clementine sends only `DISCONNECT` with `Device_Forgotten` |

Clementine sends nothing else, broadcasts included, to a connection that
isn't authenticated.

The TLS handshake, and then the first byte inside it, must each arrive
within 10 seconds, as the first byte of any connection must.

`REQUEST_PAIR` in the clear gets `DISCONNECT` with `Pairing_Refused`. Over a
device identity it re-keys. Over `p1` or `l1`, it pairs.

### Pairing

Over `p1` or `l1`, the client's first message must be `REQUEST_PAIR`,
with its name and platform. Anything else gets `DISCONNECT` with
`Pairing_Refused`. A code Clementine isn't taking fails the handshake, since
there is no key for it.

Clementine answers with `PAIRED`, which carries the client's device id, its
device secret and the server id. The client stores them before it does
anything else. The connection is then the client's, as if it had connected
with its device PSK: it goes on with `CONNECT`.

    phone                                   Clementine
      | TLS ClientHello, identity l1   ----->  |
      | <----- TLS ServerHello, Finished       |
      | REQUEST_PAIR {name, platform}  ----->  |
      | <----- PAIRED {device_id,              |
      |                device_secret,          |
      |                server_id}              |
      | CONNECT                        ----->  |
      | <----- INFO, ...                       |

From the next connection on, the client uses a `d1:` identity.

### Rules for clients

Keys:

- Hold one device secret per server id, with its device id and the group it
  was delivered over. Keep it where it is backed up and moves to a new phone
  with the user's other data: the iCloud Keychain on iOS, and storage that
  Android's backup includes. That way a new phone just works. The cost is
  that the secret is only as safe as the user's backups, which is accepted.
- Never delete a secret because a handshake failed. Replace it only when
  pairing succeeds and `PAIRED.server_id` is the server id it was held for.
  A different server id is a different Clementine, kept beside it.
- Never send early data, and ignore any session ticket.

Pairing:

- Pair only in the foreground, when the user asked for it or scanned a code.
  Background work, such as syncing kept music or a widget, never pairs.
- Before pairing from a link, ask the user, showing the host. A link for a
  server id the client already holds a secret for replaces it, which asks
  again, separately.
- Check that `PAIRED.server_id` is the link's `id`, and abort if not.
- Offer a host that isn't on a private, link-local or Tailscale network only
  after the user confirms it.

When a connection fails:

- **Can't connect:** refused, reset or timed out before a whole TLS record
  arrives. Retry quietly, and never ask the user anything.
- **Not the Clementine this phone is paired with:** a TLS alert, a reply that
  isn't TLS, or a server Finished that doesn't verify. In the foreground,
  say so calmly, and offer to pair again only when the user chooses. In the
  background, show nothing. Alerts aren't authenticated, so never act on
  which alert it was.
- Never fall back to the clear for a server the client holds a secret for,
  or for one it has seen `SERVER_FEATURE_TLS_PSK` from. Older servers don't
  know TLS and close the connection; a client that holds no secret for a
  server, and has never seen it offer TLS, may then fall back to the clear,
  in the foreground only, and shows the connection as not encrypted.
- Pairing again after a failure is always by code.
- **Removed:** `DISCONNECT` with `Device_Forgotten` over the client's own
  device identity. Forget the secret, and tell the user this Clementine
  removed the phone, with a way to pair again.

### Album covers

A server that lists `SERVER_FEATURE_COVERS` sends the covers of songs in its
library. The client asks with `REQUEST_COVERS` for the albums it's showing,
naming any song of each by its URL in the library it got with `GET_LIBRARY`,
and gets a `COVER` for each, once it's loaded. A new request replaces the
last one, so a client that has scrolled on isn't sent the covers it scrolled
past.

`max_size` is the length in pixels of a cover's longest edge. A client that
keeps covers sends the hash of the one it has, for the same `max_size`, and is
only sent the cover again if it has changed.

Clients name songs rather than image files, although the library they have
includes the covers' paths, so that a client can't read other files on the
computer.

### Artist images

A server that lists `SERVER_FEATURE_ARTIST_IMAGES` sends images for artists on
demand. The client asks with `REQUEST_ARTIST_IMAGES` for the artists it's
showing, naming each by its artist name in the library, and gets an
`ARTIST_IMAGE` for each once it's loaded. Requests are capped at 100 items
(any beyond the first 100 are ignored). A new request replaces the last one, so
a client that has scrolled on isn't sent the images it scrolled past; an empty
request drops the pending queue.

`max_size` is the length in pixels of an image's longest edge, defaulting to
200 and clamped to at most 1000. Returned images are scaled down to fit within
`max_size` while keeping their aspect ratio, and may be smaller than `max_size`
(they are never upscaled). A client that keeps artist images sends the
`known_hash` of the one it has, for the same `max_size`, and receives
`STATUS_NOT_MODIFIED` without image bytes if it has not changed.

When an image is not cached locally, Clementine fetches it on demand from
`data.clementine-player.org` and caches results on disk, so desktop users who
don't use remote artist images incur no network or disk activity.

### Media

Media is fetched with HTTP over the same port. A paired client fetches it
inside TLS, with the same device PSK, so downloads and streams are encrypted
and authenticated like everything else. HTTP inside TLS is only served to a
device identity. The paths and tokens are unchanged (see
[`design/remote-streaming.md`](design/remote-streaming.md)).

### Media sync needs a paired phone

Keeping music on the phone ([`SERVER_FEATURE_SYNC`](../ext/libclementine-remote/remotecontrolmessages.proto))
only works over TLS with a device identity, so every sync request, and every
change it makes in either direction, is authenticated. Clementine lists
`SERVER_FEATURE_SYNC`, `SERVER_FEATURE_PLAY_REPORTS`,
`SERVER_FEATURE_SYNC_STATE`, `SERVER_FEATURE_SYNC_EDITS` and
`SERVER_FEATURE_PUSH` only in the `INFO` it sends over a device identity, and
sends `SYNC_EDITS` only there. In the clear, `REQUEST_SYNC_SOURCES`,
`REQUEST_SYNC_MANIFEST`, `REPORT_PLAYS`, `REPORT_SYNC_STATE`,
`REPORT_SYNC_EDITS_RESULT` and `REPORT_PUSH_REGISTRATION` get `DISCONNECT` with
`Not_Authenticated`, and sync downloads (`/d/`) get 403. A phone that hasn't
paired asks the user to pair before it keeps any music.

### What a phone keeps

With `SERVER_FEATURE_SYNC_STATE`, a phone tells Clementine what it keeps
from it, so that Clementine can show it, such as in its Devices tab, while
the phone isn't connected. It sends `REPORT_SYNC_STATE` after `CONNECT`, and
again whenever that changes: a rule is made, changed or removed, or a sync
adds or removes songs. Each report is the whole state, and replaces the last
one; there's no reply.

A report holds the phone's rules for this server, in the phone's order, each
with an id the phone made for it (`rule_` and a UUID) and a revision that goes up each
time the rule changes there, and the songs it keeps for it; every song it
keeps, by `item_key` and `version`, with its size; and the free space where
it keeps them. Songs whose item key Clementine can't look up in its library carry
their metadata. The phone stays the owner of its rules: Clementine only
shows the copy.

### Changes from Clementine

With `SERVER_FEATURE_SYNC_EDITS`, Clementine can change what a phone keeps:
keep a new source, change how a rule refreshes and how much it keeps, or stop
keeping a rule. The phone stays the owner of its rules, and Clementine can't
reach it, so Clementine queues the changes for each phone and sends them when
the phone is there to take them.

A phone that takes changes says so in each `REPORT_SYNC_STATE`
(`CLIENT_SYNC_FEATURE_EDITS`). Then Clementine sends what's queued for it in
`SYNC_EDITS`, in the order the changes were made, and sends again as more are
made while the phone is connected, each edit once per connection. An older
phone never says so, and its queue waits.

Each edit has an id Clementine made for it (`edit_` and a UUID). Changing or
removing a rule names the rule and the revision Clementine last saw of it,
from the phone's last report. If the phone's rule has a different revision,
it was changed on the phone since, and the phone leaves it as it is. The
phone applies the edits in order, then answers with
`REPORT_SYNC_EDITS_RESULT`, an outcome for each edit, reports its state
again, and syncs. An edit it has applied before, such as one sent again after
the connection dropped before the answer arrived, gets the same outcome again
and isn't applied twice.

Clementine takes an edit off the queue once the phone has answered it,
whatever the outcome, and shows the ones that weren't applied. An edit the
phone hasn't answered is sent again when it next connects.

### Waking a phone

A phone that isn't connected finds out about queued changes only when it next
connects. With `SERVER_FEATURE_PUSH`, it can have Clementine wake it with a
push. After each `CONNECT`, and when it changes, the phone sends
`REPORT_PUSH_REGISTRATION` with the service that delivers its pushes and what
that service needs. An empty one stops them. Clementine keeps the latest, and
there's no reply.

When changes are waiting for a phone that isn't connected, Clementine waits ten
seconds for any more, then pushes. That's when one is made, and also when the
phone disconnects without answering them, and when Clementine starts. How
depends on the service:

- **APNs**, for iPhones. The phone sends its device token. Only the project may
  hold the key Apple takes pushes to the app with, so Clementine posts the
  token and the sealed message below to
  `https://data.clementine-player.org/push`, which passes them on and keeps
  neither (App Engine's request log there does have Clementine's address and
  the time).
- **Web Push** ([RFC 8030](https://www.rfc-editor.org/rfc/rfc8030)), for
  Android phones. Clementine makes a key pair for each phone and sends it the
  public key in `INFO` (`push_signing_keys`). The phone subscribes with that as
  the VAPID key, apart from any other Clementine it's paired with, and sends
  the subscription's endpoint, which has to be https, and its keys. Clementine
  encrypts the sealed message to it
  ([RFC 8291](https://www.rfc-editor.org/rfc/rfc8291)), signs the request with
  the phone's key pair ([RFC 8292](https://www.rfc-editor.org/rfc/rfc8292)), and
  posts it straight to the endpoint. No two phones share a key, so a push
  service can't tell by it that they belong together. The key is new when the
  phone pairs again, so the phone subscribes again if it changes.

  Each key comes with its algorithm, so that others can be added when push
  services take them. Today there's one for signing
  (`PUSH_SIGNATURE_ALGORITHM_ES256`) and one for encryption
  (`PUSH_ENCRYPTION_ALGORITHM_P256_AES128GCM`), which are all that Web Push
  has. Clementine will list a signing key for each algorithm it has, best
  first. The phone takes the first that it and its push service support, skips
  any it doesn't know, and says which it used. When a better one appears, the
  phone subscribes again with that.

If the service says a token or endpoint doesn't reach the app any more,
Clementine forgets it. A push that fails for another reason that may pass, such
as this computer being offline, is tried again after 5 minutes, then 10, and so
on up to about 5 hours.

A phone that gets a push may not be able to connect, such as when it's away from
home. So while changes still wait and the phone isn't connected, Clementine
pushes again after 20 minutes, then 40, and so on up to about a day. A push for
any other reason waits for that time too, until the phone has answered every
change. So a phone that a push has woken should send `REPORT_SYNC_EDITS_RESULT`
for each change before it disconnects, whatever the outcome. A phone may not get
a push at all, so it also takes changes whenever it connects for another reason.

Web Push messages are sent as urgent, to wake a phone that's dozing. Google's
service may stop treating an app's messages that way if they often don't lead
to a notification, so the Android app shows one while it syncs.

A push carries only a **nudge**: a `PushNudge` message with a count and a
reason. The phone then connects and gets what's waiting as usual. The nudge is
sealed, so the services that pass it on can't read it, or make one the phone
would take:

- Its key is the push key, from the phone's current device secret. While a
  phone re-keys, that's the old secret until it has connected with the new
  one, so it keeps both until then and tries each.
- The sealed nudge is a 12-byte nonce, new and random for each push, then the
  message encrypted with ChaCha20-Poly1305
  ([RFC 8439](https://www.rfc-editor.org/rfc/rfc8439)) without additional
  data, then the 16-byte tag.
- It doesn't say which Clementine sent it. A phone paired with several tries
  the push key of each.
- The count goes up with each push to that phone. The phone ignores a nudge
  that no key opens, or whose count isn't higher than the last one from that
  Clementine, so an old push can't be used to wake it again. The count carries
  on when the phone re-keys, and starts again when it pairs again. The phone
  sends the last count it took (`last_count`) with its registration, and
  Clementine carries on from there if its own is lower, such as after its
  settings were restored from a backup.

For a device secret of the bytes 0 to 31, the push key is
`17a9699cce139a386243938d8c2e2d4bd78bfa1c5c42f13c36a7af4fe4922c61`.
With a nonce of the bytes 32 to 43, a nudge with count 1 and reason
`PUSH_REASON_SYNC_EDITS` seals to
`202122232425262728292a2b4008b910e8bd3d542a0f12e474b72db9e4cd57f53c85219e269faf`.

### What Clementine keeps

Clementine keeps its paired clients (device id, device secret, name,
platform, when it paired, and where to push to it), and the key it signs Web
Push with, in its settings, beside the server id. So
resetting the settings, or deleting them along with the rest of Clementine's
data, unpairs every phone and gives Clementine a new server id, and each phone
pairs again. On Linux the settings file is made readable only by the user; on
Windows (the registry) and macOS (the preferences) the settings are the
user's own already. They are as sensitive as a private key: whoever copies
them can pretend to be Clementine to every paired phone.

The last report each paired phone sent of what it keeps is a file of its own,
by device id, in Clementine's config folder (`remote-sync-state`), and so are
the changes queued for it. Forgetting a phone deletes its files, and so does
starting with the phone no longer paired, such as after the settings were
reset.

### Only allow paired devices

A setting in Clementine, "Only allow paired devices", takes the remote
protocol only inside TLS, with a device identity or a pairing code: in the
clear it gets `DISCONNECT` with `Not_Authenticated`. Older clients stop
working until they update and pair. It is on for new installs, and off for
installs that already had the network remote set up, so upgrading doesn't
break their phones.

Plain HTTP for speakers and renderers (UPnP, Chromecast, Sonos, AirPlay) is
unaffected, with no setting: they can't do TLS, and each URL they're given
works only from that speaker's address. The setting doesn't open anything
else to HTTP in the clear: sync downloads (`/d/`) get 403 there whenever
encryption is on, whatever the setting.

#### The auth code

The auth code only applies to connections in the clear. A paired client
never sends one. Clementine's settings no longer show it, but an auth code
set before keeps working for clients that haven't paired, until a future
release stops taking clear connections.
