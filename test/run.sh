#!/bin/bash
# run.sh <nombre> <segundos> [clave=valor ...]  Ejecuta el plugin en libobs para Windows (Wine).
cd "$(dirname "$0")"; T=$PWD; R=$(dirname "$T"); name=$1; secs=$2; shift 2
export WINEPREFIX=$T/wine WINEDEBUG=-all DISPLAY=:77 HOME=$T/home
w() { echo "Z:${1//\//\\}"; }
mkdir -p out config
export WINEPATH=$(w "$R/deps/obs-win/bin/64bit")
cd "$R/deps/obs-win/bin/64bit"
cp "$R/build/harness.exe" .
timeout $((secs + 40)) wine ./harness.exe "Z:$R/build/moonlight-source.dll" "Z:$R/data" "Z:$T/config" "$secs" \
  "Z:$T/out/$name.ppm" "$@" >"$T/out/$name.log" 2>&1
echo "salida $?" >>"$T/out/$name.log"
