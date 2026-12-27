#!/bin/bash
# Vincula el plugin con el Sunshine de prueba usando el PIN que muestra.
cd "$(dirname "$0")"; rm -f out/pair.log; A=(-sk -u prueba:prueba); U=https://127.0.0.1:47990/api
./run.sh pair ${1:-14} address=127.0.0.1 port=47989 pair=1 &
for i in $(seq 60); do pin=$(grep -aoP 'PIN: \K\d{4}' out/pair.log 2>/dev/null | head -1); [ -n "$pin" ] && break; sleep .3; done
for i in $(seq 20); do pend=$(curl "${A[@]}" $U/pin); id=$(grep -oiP '[0-9a-f]{32}' <<<"$pend" | head -1); [ -n "$id" ] && break; sleep .3; done
echo "PIN $pin pendiente: $pend"
curl "${A[@]}" -H 'Content-Type: application/json' -d "{\"pairing_id\":\"$id\",\"pin\":\"$pin\",\"name\":\"OBS prueba\"}" $U/pin; echo
wait; cat out/pair.log
