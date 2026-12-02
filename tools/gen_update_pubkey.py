#!/usr/bin/env python3
"""Generate src/uefi/update_pubkey.h from an RSA private key."""
import re
import subprocess
import sys

key = sys.argv[1] if len(sys.argv) > 1 else "tools/update-test-key.pem"
out = sys.argv[2] if len(sys.argv) > 2 else "src/uefi/update_pubkey.h"
text = subprocess.check_output(["openssl", "rsa", "-in", key, "-noout",
                                "-modulus"], text=True)
hex_mod = re.search(r"Modulus=([0-9A-Fa-f]+)", text).group(1)
raw = bytes.fromhex(hex_mod)
assert len(raw) == 256, len(raw)
limbs = []
for i in range(64):
    start = 255 - i * 4 - 3
    chunk = raw[start:start + 4]
    limbs.append(int.from_bytes(chunk, "big"))
with open(out, "w", encoding="ascii") as f:
    f.write("/* Generated from %s; replace for a production key. */\n" % key)
    f.write("#ifndef FINTE_UPDATE_PUBKEY_H\n#define FINTE_UPDATE_PUBKEY_H\n")
    f.write("#include <stdint.h>\n\n")
    f.write("static const uint32_t update_rsa_modulus[64] = {\n")
    for i in range(0, 64, 8):
        f.write("    " + ", ".join("0x%08xu" % v for v in limbs[i:i + 8]) +
                ",\n")
    f.write("};\n\n#endif\n")
print(out)
