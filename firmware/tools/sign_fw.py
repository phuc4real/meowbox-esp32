"""Sign a MeowBox firmware file for updates over the air (components/net/ota_sig.c).

  py -3.14 tools/sign_fw.py keygen                 # once: new release key + components/net/ota_pubkey.h
  py -3.14 tools/sign_fw.py sign build/meowbox.bin # -> build/meowbox-signed.bin (or -o FILE)
  py -3.14 tools/sign_fw.py check FILE             # is FILE signed with the key in ota_pubkey.h?

The private key never goes into the repo: it lives in MEOWBOX_SIGN_KEY, default ~/.meowbox/ota-signing-key.pem.
Keep a copy somewhere safe: without it no new firmware can be installed over the air on speakers that trust it
(flashing over USB still works, and a firmware with a new key can be installed that way).
Trailer (72 bytes): b"MBSG", key id (uint32 little endian), ECDSA P-256 signature r || s of SHA-256(image).
"""
import argparse
import hashlib
import os
import struct
import sys
from pathlib import Path

from cryptography.hazmat.primitives import hashes, serialization
from cryptography.hazmat.primitives.asymmetric import ec
from cryptography.hazmat.primitives.asymmetric.utils import Prehashed, decode_dss_signature, encode_dss_signature

HERE = Path(__file__).resolve().parent
PUB_H = HERE.parent / "components" / "net" / "ota_pubkey.h"
KEY = Path(os.environ.get("MEOWBOX_SIGN_KEY", Path.home() / ".meowbox" / "ota-signing-key.pem"))
MAGIC, SIG_LEN = b"MBSG", 72


def key_id(pub: bytes) -> int:
    return struct.unpack("<I", hashlib.sha256(pub).digest()[:4])[0]


def load_key():
    if not KEY.exists():
        sys.exit(f"no signing key at {KEY} (run: sign_fw.py keygen, or set MEOWBOX_SIGN_KEY)")
    return serialization.load_pem_private_key(KEY.read_bytes(), None)


def pub_point(k) -> bytes:
    return k.public_key().public_bytes(serialization.Encoding.X962, serialization.PublicFormat.UncompressedPoint)


def keygen(a):
    if KEY.exists() and not a.force:
        sys.exit(f"{KEY} exists: keep it (speakers trust it). --force makes a new one.")
    k = ec.generate_private_key(ec.SECP256R1())
    KEY.parent.mkdir(parents=True, exist_ok=True)
    KEY.write_bytes(k.private_bytes(serialization.Encoding.PEM, serialization.PrivateFormat.PKCS8,
                                    serialization.NoEncryption()))
    write_header(pub_point(k))
    print(f"private key: {KEY}  (back it up, never commit it)\npublic key:  {PUB_H}")


def write_header(pub: bytes):
    rows = ",\n".join("    " + ", ".join(f"0x{b:02x}" for b in pub[i:i + 13]) for i in range(0, len(pub), 13))
    PUB_H.write_text(
        "/* Public key that signs firmware updates (tools/sign_fw.py keygen writes this file). Generated: do not edit. */\n"
        "#pragma once\n#include <stdint.h>\n\n"
        f"#define OTA_KEY_ID {key_id(pub)}u\n"
        f"static const uint8_t OTA_PUBKEY[65] = {{\n{rows},\n}};\n", encoding="utf-8", newline="\n")


def sign(a):
    k = load_key()
    pub = pub_point(k)
    img = Path(a.file).read_bytes()
    if img[-SIG_LEN:-SIG_LEN + 4] == MAGIC:
        img = img[:-SIG_LEN]  # signed before: sign again
    if not img or img[0] != 0xE9:
        sys.exit(f"{a.file}: not an ESP32 app image")
    r, s = decode_dss_signature(k.sign(hashlib.sha256(img).digest(), ec.ECDSA(Prehashed(hashes.SHA256()))))
    out = Path(a.out) if a.out else Path(a.file).with_name(Path(a.file).stem + "-signed.bin")
    out.write_bytes(img + MAGIC + struct.pack("<I", key_id(pub)) + r.to_bytes(32, "big") + s.to_bytes(32, "big"))
    print(out)


def check(a):
    data = Path(a.file).read_bytes()
    txt = PUB_H.read_text(encoding="utf-8")
    pub = bytes(int(x, 16) for x in txt[txt.index("{") + 1:txt.index("}")].replace(",", " ").split())
    if data[-SIG_LEN:-SIG_LEN + 4] != MAGIC:
        sys.exit("not signed")
    kid, r, s = struct.unpack("<I", data[-68:-64])[0], data[-64:-32], data[-32:]
    if kid != key_id(pub):
        sys.exit(f"signed with key {kid}, ota_pubkey.h has {key_id(pub)}")
    ec.EllipticCurvePublicKey.from_encoded_point(ec.SECP256R1(), pub).verify(
        encode_dss_signature(int.from_bytes(r, "big"), int.from_bytes(s, "big")),
        hashlib.sha256(data[:-SIG_LEN]).digest(), ec.ECDSA(Prehashed(hashes.SHA256())))
    print("signature ok")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sp = ap.add_subparsers(dest="cmd", required=True)
    p = sp.add_parser("keygen")
    p.add_argument("--force", action="store_true")
    p.set_defaults(fn=keygen)
    p = sp.add_parser("sign")
    p.add_argument("file")
    p.add_argument("-o", "--out")
    p.set_defaults(fn=sign)
    p = sp.add_parser("check")
    p.add_argument("file")
    p.set_defaults(fn=check)
    a = ap.parse_args()
    a.fn(a)


if __name__ == "__main__":
    main()
