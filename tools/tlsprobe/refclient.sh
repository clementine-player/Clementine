#!/bin/bash
# Reference TLS client (OpenSSL 3.5 or later): runs each of refserver.sh's cases against HOST, to
# find what a server (qtlsprobe, or refserver.sh itself) accepts. One "REFCLIENT {json}" per case.
#   refclient.sh HOST
set -u
HOST=${1:-127.0.0.1}
OPENSSL=${OPENSSL:-openssl}
PSK=000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f
ver=$("$OPENSSL" version)
run() { # case port args...
  local name=$1 port=$2; shift 2
  local out
  out=$( (printf 'GET / HTTP/1.0\r\n\r\n'; sleep 1) | timeout 10 "$OPENSSL" s_client -connect "$HOST:$port" \
    -keymatexport EXPORTER-clementine-probe -keymatexportlen 32 "$@" 2>&1)
  local proto cipher group exporter ok=false
  proto=$(grep -m1 -oE '^ *Protocol *: *\S+' <<<"$out" | awk '{print $NF}')
  cipher=$(grep -m1 -oE '^ *Cipher *: *\S+' <<<"$out" | awk '{print $NF}')
  group=$(grep -m1 -oE 'Negotiated TLS1.3 group: \S+' <<<"$out" | awk '{print $NF}')
  [ -z "$group" ] && group=$(grep -m1 -oE '(Peer|Server) Temp Key: [^,]+' <<<"$out" | sed 's/.*Key: //')
  exporter=$(grep -m1 -oE 'Keying material: [0-9A-F]+' <<<"$out" | awk '{print $NF}')
  [ -n "$cipher" ] && [ "$cipher" != "0000" ] && [ "$cipher" != "(NONE)" ] && ok=true
  local err
  err=$(grep -m1 -E 'alert|error|errno' <<<"$out" | tr -d '"\\' | cut -c1-200)
  printf 'REFCLIENT {"case":"%s","port":%s,"ok":%s,"protocol":"%s","cipher":"%s","group":"%s","exporter":"%s","error":"%s","client":"%s"}\n' \
    "$name" "$port" "$ok" "$proto" "$cipher" "$group" "$exporter" "$err" "$ver"
}
run baseline 4400
run default-groups 4409
i=1; for g in X25519MLKEM768 SecP256r1MLKEM768 SecP384r1MLKEM1024 MLKEM512 MLKEM768 MLKEM1024 X25519 secp256r1; do
  run group-$g $((4400+i)) -groups $g; i=$((i+1)); done
i=11; for k in ecdsa rsa ed25519 mldsa44 mldsa65 mldsa87; do run cert-$k $((4400+i)) -tls1_3; i=$((i+1)); done
run cert-ecdsa-qsslkey 4417 -tls1_3
run cert-rsa-qsslkey 4418 -tls1_3
run psk13 4421 -tls1_3 -psk $PSK -psk_identity clementine
run psk12 4422 -tls1_2 -cipher PSK -psk $PSK -psk_identity clementine
run psk13-mlkem1024 4423 -tls1_3 -groups MLKEM1024 -psk $PSK -psk_identity clementine
run exporter 4430 -tls1_3
