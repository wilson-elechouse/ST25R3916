"""Verify the 32-byte signature printed by IdentifyIcodeDna."""

import argparse

from ecdsa import BadSignatureError, SECP128r1, VerifyingKey


# NXP ICODE family public key published in Proxmark3's originality key table.
PUBLIC_KEY = bytes.fromhex(
    "048878A2A2D3EEC336B4F261A082BD71F9BE11C4E2E896648B32EFA59CEA6E59F0"
)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("uid", help="8-byte UID in display order (E0 first)")
    parser.add_argument("signature", help="32-byte R||S signature in response order")
    args = parser.parse_args()
    try:
        uid = bytes.fromhex(args.uid)
        signature = bytes.fromhex(args.signature)
    except ValueError:
        parser.error("UID and signature must be hexadecimal")
    if len(uid) != 8 or uid[:2] != bytes.fromhex("E004") or len(signature) != 32:
        parser.error("expected an 8-byte E004... UID and a 32-byte signature")

    key = VerifyingKey.from_string(PUBLIC_KEY, curve=SECP128r1)
    try:
        key.verify_digest(signature, uid[::-1])
    except BadSignatureError:
        print("NXP originality signature: INVALID")
        return 1
    print("NXP originality signature: VALID")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
