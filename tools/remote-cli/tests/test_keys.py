"""The keys against the vectors in tests/remotepairing_test.cpp, which
Clementine's own keys are checked against too."""

import pytest

from clementine_remote import keys


def test_hkdf_matches_rfc5869_test_case_3() -> None:
    assert keys.hkdf(b"", b"\x0b" * 22, 42) == bytes.fromhex(
        "8da4e775a563c18f715f802a063c5a31b8a11f5c5ee1879ec3454e5f3c"
        "738d2d9d201395faa4b61a96c8"
    )


def test_pairing_key_comes_from_the_canonical_code() -> None:
    assert keys.pairing_key(
        "mango-dime-prong-bok-canon-stung-clash-panda"
    ) == bytes.fromhex(
        "58d76f908c6238941c5f455faea49fc3eea0eaa85818d53c05e29effa85418d8"
    )


def test_device_keys_come_from_the_secret() -> None:
    secret = bytes(range(32))
    assert keys.device_psk(secret) == bytes.fromhex(
        "da170f72d5f6d4e691601317a2d5ccdc0fbf014fc1c285690e5602ea1597b238"
    )
    assert keys.identity_key(secret) == bytes.fromhex(
        "c6eeb6899162a061234a4705de119d6e145107acc48d93998c4bcc6e9db3d46e"
    )
    assert (
        keys.device_identity(secret, nonce=bytes(range(32, 48)))
        == "d1:ICEiIyQlJicoKSorLC0uLw.sxak4TIoD-Ytp_6yfOlpZw"
    )


def test_each_connection_has_its_own_identity() -> None:
    secret = bytes(range(32))
    first, second = keys.device_identity(secret), keys.device_identity(secret)
    assert first != second
    assert len(first) == 48


def test_link_key_comes_from_the_link_secret() -> None:
    assert keys.link_key(bytes(range(32))) == bytes.fromhex(
        "2a4a5e0c7234badf52c149b9287b69d5dab6b355416cf278e3220325aeedc21f"
    )
    assert (
        keys.to_base64url(bytes(range(32)))
        == "AAECAwQFBgcICQoLDA0ODxAREhMUFRYXGBkaGxwdHh8"
    )


def test_typed_codes_are_made_canonical() -> None:
    words = keys.pairing_words()
    assert words is not None and len(words) == 1295
    assert (
        keys.canonical_pairing_code(
            "  Mango dime, PRONG-bok\ncanon 1 stung clash panda ", words
        )
        == "mango-dime-prong-bok-canon-stung-clash-panda"
    )


def test_only_ascii_letters_are_lower_cased() -> None:
    # The Kelvin sign lower-cases to k by Unicode's rules, but isn't a letter
    # here, so it separates words.
    with pytest.raises(keys.PairingCodeError, match="8 words, not 9"):
        keys.canonical_pairing_code(
            "mango dime prong bok canon stung clash pa\u212anda"
        )


def test_codes_need_eight_known_words() -> None:
    words = keys.pairing_words()
    with pytest.raises(keys.PairingCodeError, match="not 7"):
        keys.canonical_pairing_code("mango dime prong bok canon stung clash", words)
    with pytest.raises(keys.PairingCodeError, match="'zzz'"):
        keys.canonical_pairing_code("mango dime prong bok canon stung clash zzz", words)


def test_links_are_parsed() -> None:
    link = keys.parse_pairing_link(
        "clementine-remote://pair?v=1&host=192.168.1.20&host=fd00%3A%3A1"
        "&host=zem.local&port=5500&id=0b5c2f3e-7a41-4d8e-9c1f-2a6b8d4e0f13"
        "&secret=AAECAwQFBgcICQoLDA0ODxAREhMUFRYXGBkaGxwdHh8&later=ignored"
    )
    assert link.hosts == ["192.168.1.20", "fd00::1", "zem.local"]
    assert link.port == 5500
    assert link.server_id == "0b5c2f3e-7a41-4d8e-9c1f-2a6b8d4e0f13"
    assert link.secret == bytes(range(32))


@pytest.mark.parametrize(
    "link",
    [
        "https://pair?v=1&host=a&port=1&id=x&secret=AAECAwQFBgcICQoLDA0ODxAREhMUFRYXGBkaGxwdHh8",
        "clementine-remote://pair?v=2&host=a&port=1&id=x&secret=AAECAwQFBgcICQoLDA0ODxAREhMUFRYXGBkaGxwdHh8",
        "clementine-remote://pair?v=1&port=1&id=x&secret=AAECAwQFBgcICQoLDA0ODxAREhMUFRYXGBkaGxwdHh8",
        "clementine-remote://pair?v=1&host=a&port=1&id=x&secret=AAEC",
        "clementine-remote://pair?v=1&host=a&port=0&id=x&secret=AAECAwQFBgcICQoLDA0ODxAREhMUFRYXGBkaGxwdHh8",
    ],
)
def test_bad_links_are_refused(link: str) -> None:
    with pytest.raises(keys.PairingLinkError):
        keys.parse_pairing_link(link)
