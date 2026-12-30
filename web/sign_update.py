#!/usr/bin/env python3
"""Sign a Zenest firmware file for updates (Wi-Fi and SD card).

Appends a 128-byte trailer to the .bin: b"TNSIG001", 4-byte key id, 4-byte image length (little endian), the ECDSA
P-256 signature (r||s, 64 bytes) of SHA-256(image), then zero padding. The device (update_install in main/main.c)
refuses an update whose trailer is missing or whose signature does not match the public key in main/update_key.h.
The bootloader and the web installer ignore the trailer (it lies after the end of the app image).

Keep the private key outside the repo. The default location is
~/.config/zenest/ota-signing-key.pem. Override it with ZENEST_SIGN_KEY.

Usage: python sign_update.py firmware.bin [more.bin ...]      (re-signing replaces an existing trailer)
       python sign_update.py --check firmware.bin              (verify only)
"""
import hashlib
import os
import re
import struct
import sys
from pathlib import Path

from cryptography.exceptions import InvalidSignature
from cryptography.hazmat.primitives import hashes, serialization
from cryptography.hazmat.primitives.asymmetric import ec
from cryptography.hazmat.primitives.asymmetric.utils import decode_dss_signature, encode_dss_signature

MAGIC = b"TNSIG001"
TRAILER = 128
KEY = Path(os.environ.get("ZENEST_SIGN_KEY", "~/.config/zenest/ota-signing-key.pem")).expanduser()
HEADER = Path(__file__).resolve().parents[1] / "main/update_key.h"


def split(data):
    """(image, trailer or None)"""
    if len(data) > TRAILER and data[-TRAILER:-TRAILER + 8] == MAGIC:
        n = struct.unpack("<I", data[-TRAILER + 12:-TRAILER + 16])[0]
        if n == len(data) - TRAILER:
            return data[:-TRAILER], data[-TRAILER:]
    return data, None


def public_point(pub):
    return pub.public_bytes(serialization.Encoding.X962, serialization.PublicFormat.UncompressedPoint)


def key_id(pub):
    return hashlib.sha256(public_point(pub)).digest()[:4]


def firmware_public_key():
    header = HEADER.read_text()

    def field(name, size):
        value = re.search(rf"\b{name}\[{size}\]\s*=\s*\{{([^}}]+)\}}", header)
        if value is None:
            sys.exit(f"{name} missing from {HEADER}")
        return bytes(int(byte, 16) for byte in re.findall(r"0x[0-9a-fA-F]{2}", value[1]))

    pub = ec.EllipticCurvePublicKey.from_encoded_point(ec.SECP256R1(), field("UPDATE_PUBKEY", 65))
    if key_id(pub) != field("UPDATE_KEY_ID", 4):
        sys.exit(f"Public key ID mismatch in {HEADER}")
    return pub


def check(path, pub):
    image, tr = split(path.read_bytes())
    if tr is None:
        return "NOT SIGNED"
    if tr[8:12] != key_id(pub):
        return "signed with another key (id %s)" % tr[8:12].hex()
    r = int.from_bytes(tr[16:48], "big")
    s = int.from_bytes(tr[48:80], "big")
    try:
        pub.verify(encode_dss_signature(r, s), image, ec.ECDSA(hashes.SHA256()))
        return "OK (key id %s, %d bytes)" % (tr[8:12].hex(), len(image))
    except InvalidSignature:
        return "BAD SIGNATURE"


def main():
    args = sys.argv[1:]
    if not args or args == ["--check"]:
        sys.exit(__doc__)
    pub = firmware_public_key()
    if args[0] == "--check":
        verified = True
        for p in args[1:]:
            result = check(Path(p), pub)
            print(f"{p}: {result}")
            verified &= result.startswith("OK ")
        return 0 if verified else 1
    if not KEY.is_file():
        sys.exit(f"Signing key not found: {KEY}\nSet ZENEST_SIGN_KEY or restore the Zenest key from backup.")
    priv = serialization.load_pem_private_key(KEY.read_bytes(), password=None)
    if (not isinstance(priv, ec.EllipticCurvePrivateKey)
        or not isinstance(priv.curve, ec.SECP256R1)
        or public_point(priv.public_key()) != public_point(pub)):
        sys.exit(f"Signing key does not match {HEADER}")
    for p in map(Path, args):
        image, _ = split(p.read_bytes())
        if image[:1] != b"\xE9":
            sys.exit("%s does not look like an ESP32 app image" % p)
        r, s = decode_dss_signature(priv.sign(image, ec.ECDSA(hashes.SHA256())))
        tr = MAGIC + key_id(pub) + struct.pack("<I", len(image)) + r.to_bytes(32, "big") + s.to_bytes(32, "big")
        tr += b"\0" * (TRAILER - len(tr))
        p.write_bytes(image + tr)
        print("%s: signed (key id %s, %d bytes + %d)" % (p, key_id(pub).hex(), len(image), TRAILER))


if __name__ == "__main__":
    sys.exit(main())
