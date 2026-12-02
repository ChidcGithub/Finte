#!/bin/bash
# Sign build/uefi/BOOTX64.EFI for UEFI Secure Boot.
# The production key is kept outside the repository; pass SB_KEY/SB_CERT or
# place them in ~/.finte/secureboot/.
set -u
cd "$(dirname "$0")/.." || exit 1

KEY=${SB_KEY:-}
CERT=${SB_CERT:-}
if [ -z "$KEY" ] || [ -z "$CERT" ]; then
    for d in "$HOME/.finte/secureboot" \
             "/mnt/c/Users/$USER/.finte/secureboot"; do
        if [ -z "$KEY" ] && [ -f "$d/finte-secureboot.key" ]; then
            KEY="$d/finte-secureboot.key"
        fi
        if [ -z "$CERT" ] && [ -f "$d/finte-secureboot.crt" ]; then
            CERT="$d/finte-secureboot.crt"
        fi
    done
fi
KEY=${KEY:-$HOME/.finte/secureboot/finte-secureboot.key}
CERT=${CERT:-$HOME/.finte/secureboot/finte-secureboot.crt}
SBSIGN=${SBSIGN:-sbsign}
SBVERIFY=${SBVERIFY:-sbverify}
LOADER=${LOADER:-build/uefi/BOOTX64.EFI}

if [ ! -f "$LOADER" ]; then
    echo "sign-loader: missing $LOADER (run make uefi first)"
    exit 1
fi
if [ ! -f "$KEY" ] || [ ! -f "$CERT" ]; then
    echo "sign-loader: missing key or certificate"
    echo "  key:  $KEY"
    echo "  cert: $CERT"
    echo "Set SB_KEY and SB_CERT to the production signing key and certificate."
    exit 1
fi
if ! command -v "$SBSIGN" >/dev/null 2>&1; then
    echo "sign-loader: $SBSIGN not found (install sbsigntool)"
    exit 1
fi
if command -v "$SBVERIFY" >/dev/null 2>&1 &&
   "$SBVERIFY" --cert "$CERT" "$LOADER" >/dev/null 2>&1; then
    echo "sign-loader: $LOADER is already signed with this certificate"
    exit 0
fi

if [ ! -f "$LOADER.unsigned" ]; then
    cp "$LOADER" "$LOADER.unsigned"
fi
"$SBSIGN" --key "$KEY" --cert "$CERT" --output "$LOADER.signed" "$LOADER" ||
    exit 1
if command -v "$SBVERIFY" >/dev/null 2>&1; then
    "$SBVERIFY" --cert "$CERT" "$LOADER.signed" || exit 1
fi
mv "$LOADER.signed" "$LOADER"
echo "sign-loader: $LOADER signed"
openssl x509 -in "$CERT" -noout -subject -fingerprint -sha256 2>/dev/null ||
    true
