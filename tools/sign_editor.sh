#!/bin/sh
# sign_editor.sh - signs a level editor release (its own repo, upd::kEditorRepo) for the launcher's Editor page.
#   tools/sign_editor.sh key  <private.pem>             new P-256 key in private.pem (kept offline, never committed),
#                                                       and prints the bytes to put in launcher/editor_key.inc
#   tools/sign_editor.sh sign <private.pem> <dir>       writes <dir>/SHA256SUMS.txt.sig: base64 of the 64-byte ECDSA
#                                                       P-256 signature (r then s) of <dir>/SHA256SUMS.txt, then checks
#                                                       it against launcher/editor_key.inc the way the launcher will
# Upload SHA256SUMS.txt.sig with the release's zips and SHA256SUMS.txt: the launcher installs no editor without it.
set -eu
die() { echo "sign_editor.sh: $*" >&2; exit 1; }
command -v openssl >/dev/null || die "needs openssl"
root=$(cd "$(dirname "$0")/.." && pwd)
hex_of() { od -An -tx1 | tr -d ' \n'; }
# hex digits on stdin -> those bytes (POSIX printf: octal escapes)
unhex() { printf "$(sed 's/../& /g' | awk '{ for (i = 1; i <= NF; i++) printf "\\%03o", (index("0123456789abcdef", substr($i, 1, 1)) - 1) * 16 + index("0123456789abcdef", substr($i, 2, 1)) - 1 }')"; }

case "${1:-}" in
key)
    [ $# -eq 2 ] || die "usage: $0 key <private.pem>"
    [ -e "$2" ] && die "$2 already exists"
    (umask 077 && openssl ecparam -name prime256v1 -genkey -noout -out "$2")
    pt=$(openssl ec -in "$2" -pubout -outform DER 2>/dev/null | tail -c 64 | hex_of)
    printf '%s' "4543533120000000$pt" | sed 's/../0x&, /g' | fold -w 72 | sed 's/ $//; s/^/    /'
    echo
    ;;
sign)
    [ $# -eq 3 ] || die "usage: $0 sign <private.pem> <dir>"
    sums="$3/SHA256SUMS.txt"
    [ -f "$sums" ] || die "missing $sums"
    tmp=$(mktemp -d)
    trap 'rm -rf "$tmp"' EXIT
    openssl dgst -sha256 -sign "$2" -out "$tmp/der" "$sums"
    # DER SEQUENCE { INTEGER r, INTEGER s } -> r || s, each 32 bytes
    der=$(hex_of < "$tmp/der")
    rs=$(printf '%s' "$der" | awk '{
        h = $0; p = 5; if (substr(h, 3, 2) == "81") p = 7
        out = ""
        for (i = 0; i < 2; i++) {
            len = 0; l = substr(h, p + 2, 2)
            len = index("0123456789abcdef", substr(l, 1, 1)) * 16 + index("0123456789abcdef", substr(l, 2, 1)) - 17
            v = substr(h, p + 4, len * 2)
            while (length(v) > 64 && substr(v, 1, 2) == "00") v = substr(v, 3)
            while (length(v) < 64) v = "00" v
            out = out v; p += 4 + len * 2
        }
        print out }')
    [ ${#rs} -eq 128 ] || die "unexpected signature"
    printf '%s' "$rs" | unhex > "$tmp/raw"
    [ "$(wc -c < "$tmp/raw" | tr -d ' ')" -eq 64 ] || die "unexpected signature size"
    # check it with the key compiled into the launcher
    pub=$(grep -o '0x[0-9A-Fa-f][0-9A-Fa-f]' "$root/launcher/editor_key.inc" | sed 's/0x//' | tr -d '\n' | tr 'A-F' 'a-f')
    [ ${#pub} -eq 144 ] || die "launcher/editor_key.inc does not hold a 72-byte public key"
    printf '%s' "3059301306072a8648ce3d020106082a8648ce3d03010703420004${pub#4543533120000000}" | unhex > "$tmp/spki.der"
    openssl pkey -pubin -inform DER -in "$tmp/spki.der" -out "$tmp/pub.pem" 2>/dev/null || die "bad key in launcher/editor_key.inc"
    openssl dgst -sha256 -verify "$tmp/pub.pem" -signature "$tmp/der" "$sums" >/dev/null ||
        die "$2 is not the key in launcher/editor_key.inc: launchers would refuse this editor"
    openssl base64 -A < "$tmp/raw" > "$3/SHA256SUMS.txt.sig.tmp"
    echo >> "$3/SHA256SUMS.txt.sig.tmp"
    mv "$3/SHA256SUMS.txt.sig.tmp" "$3/SHA256SUMS.txt.sig"
    echo "$3/SHA256SUMS.txt.sig (signed $(wc -c < "$sums" | tr -d ' ') bytes of SHA256SUMS.txt)"
    ;;
*) die "usage: $0 key <private.pem> | sign <private.pem> <dir>" ;;
esac
