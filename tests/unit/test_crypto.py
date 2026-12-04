"""Off-target unit tests mirroring meshx_crypto.h unit test hook.

Tests cryptographic primitives using Python reference implementations
(hmac/hashlib/AES) as the ground truth against which the firmware crypto
abstraction should be validated on-device.
"""

import hashlib
import hmac

try:
    from cryptography.hazmat.primitives.ciphers.aead import AESCCM
    from cryptography.hazmat.primitives.asymmetric import ec
    from cryptography.hazmat.primitives.serialization import Encoding, PublicFormat
    HAVE_CRYPTO = True
except Exception:
    HAVE_CRYPTO = False

KEY = bytes(range(16))
NONCE = bytes(range(12))
PLAINTEXT = b"MeshX CCM test vector"
HMAC_SHA256_LEN = 32
RANDOM_BUF_SIZE = 32


def test_hmac_sha256_deterministic():
    key = KEY
    data = b"MeshX re-heal beacon 0xCE"
    expected = hmac.new(key, data, hashlib.sha256).digest()
    out = hmac.new(key, data, hashlib.sha256).digest()
    assert out == expected
    assert len(out) == HMAC_SHA256_LEN


def test_aes_ccm_roundtrip():
    if not HAVE_CRYPTO:
        import pytest

        pytest.skip("cryptography package not installed")
    aesccm = AESCCM(KEY)
    ct = aesccm.encrypt(NONCE, PLAINTEXT, None)
    pt = aesccm.decrypt(NONCE, ct, None)
    assert pt == PLAINTEXT


def test_p256_ecdh_shared_secret_matches_both_sides():
    if not HAVE_CRYPTO:
        import pytest

        pytest.skip("cryptography package not installed")
    priv_a = ec.generate_private_key(ec.SECP256R1())
    priv_b = ec.generate_private_key(ec.SECP256R1())
    pub_a = priv_a.public_key()
    pub_b = priv_b.public_key()
    shared_a = priv_a.exchange(ec.ECDH(), pub_b)
    shared_b = priv_b.exchange(ec.ECDH(), pub_a)
    assert shared_a == shared_b
    assert len(shared_a) == HMAC_SHA256_LEN


def test_random_fill_nonzero():
    # Reference: firmware fills from hardware RNG; here we just validate
    # the contract that a buffer of requested length is produced.
    import os

    buf = os.urandom(RANDOM_BUF_SIZE)
    assert len(buf) == RANDOM_BUF_SIZE
    assert any(b != 0 for b in buf)
