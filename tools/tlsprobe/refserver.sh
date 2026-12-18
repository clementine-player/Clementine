#!/bin/bash
# Reference TLS servers (OpenSSL 4), one port per feature under test.
# Logs go to $OUT (default /out), one file per port.
set -u
OPENSSL=${OPENSSL:-openssl}
OUT=${OUT:-/out}; mkdir -p "$OUT/certs"; cd "$OUT/certs"
"$OPENSSL" version | tee "$OUT/openssl-version.txt"
mk() { # name keygen-args...
  local n=$1; shift
  "$OPENSSL" genpkey "$@" -out $n.key 2>/dev/null
  "$OPENSSL" req -new -x509 -key $n.key -out $n.crt -days 30 -subj "/CN=probe-$n" 2>/dev/null
}
mk ecdsa -algorithm EC -pkeyopt ec_paramgen_curve:P-256
mk rsa -algorithm RSA -pkeyopt rsa_keygen_bits:2048
mk ed25519 -algorithm ED25519
mk mldsa44 -algorithm ML-DSA-44
mk mldsa65 -algorithm ML-DSA-65
mk mldsa87 -algorithm ML-DSA-87
for f in *.crt; do "$OPENSSL" x509 -in $f -noout -text | grep -m1 "Signature Algorithm" | sed "s/^/$f: /"; done
[ -n "${CERTS_ONLY:-}" ] && exit 0
PSK=000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f
EXP="-keymatexport EXPORTER-clementine-probe -keymatexportlen 32"
srv() { # port log-name args...
  local port=$1 name=$2; shift 2
  ( while true; do tail -f /dev/null | "$OPENSSL" s_server -accept $port -naccept 1000 -trace $EXP "$@" >>"$OUT/$port-$name.log" 2>&1; sleep 1; done ) &
}
C="-cert ecdsa.crt -key ecdsa.key"
# Baseline: everything OpenSSL offers, ECDSA cert. -www returns a page with the session details.
srv 4400 baseline $C -www -groups X25519MLKEM768:SecP256r1MLKEM768:SecP384r1MLKEM1024:MLKEM1024:MLKEM768:MLKEM512:X25519:secp256r1:secp384r1
# One group each, TLS 1.3 only.
i=1; for g in X25519MLKEM768 SecP256r1MLKEM768 SecP384r1MLKEM1024 MLKEM512 MLKEM768 MLKEM1024 X25519 secp256r1; do
  srv $((4400+i)) group-$g $C -www -tls1_3 -groups $g; i=$((i+1)); done
# Default groups (what a server that sets none offers).
srv 4409 default-groups $C -www -tls1_3
# One certificate type each, TLS 1.3 only, default groups.
i=11; for k in ecdsa rsa ed25519 mldsa44 mldsa65 mldsa87; do
  srv $((4400+i)) cert-$k -cert $k.crt -key $k.key -www -tls1_3; i=$((i+1)); done
# Duplicates of 4411/4412, matching qtlsprobe's QSslKey cases.
srv 4417 cert-ecdsa-qsslkey $C -www -tls1_3
srv 4418 cert-rsa-qsslkey -cert rsa.crt -key rsa.key -www -tls1_3
# TLS 1.3 external PSK (psk_dhe_ke, ML-KEM groups allowed), and TLS 1.2 PSK.
srv 4421 psk13 -nocert -psk $PSK -psk_identity clementine -tls1_3 -www -groups X25519MLKEM768:MLKEM1024:X25519:secp256r1
srv 4422 psk12 -nocert -psk $PSK -psk_identity clementine -tls1_2 -cipher PSK -www
# Same as 4421 but ML-KEM-1024 only.
srv 4423 psk13-mlkem1024 -nocert -psk $PSK -psk_identity clementine -tls1_3 -www -groups MLKEM1024
# Exporter check: no -www, so s_server prints the keying material for each connection.
srv 4430 exporter $C -tls1_3
echo "servers up"; touch "$OUT/ready"
wait
