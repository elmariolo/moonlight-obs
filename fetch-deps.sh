#!/bin/bash
# Descarga (una sola vez) OBS 33.0.3 y sus dependencias, contra los que se enlaza el plugin.
set -euo pipefail
cd "$(dirname "$0")"; mkdir -p deps; cd deps
get() { # url archivo sha256 carpeta
  [ -d "$4" ] && return
  [ -f "$2" ] || curl -fsSL -o "$2" "$1"
  echo "$3  $2" | sha256sum -c --quiet
  mkdir "$4" && (cd "$4" && 7z x -y "../$2" >/dev/null)
}
get https://github.com/obsproject/obs-studio/releases/download/33.0.3/OBS-Studio-33.0.3-Windows-x64.zip \
  obs-win.zip 18a68c325adbda6f6082d5281021a8d1e35a6432842800618e8690b71925c107 obs-win
get https://github.com/obsproject/obs-deps/releases/download/2026-10-23/windows-deps-2026-10-23-x64.zip \
  obs-deps.zip 7508972a867a0ef68c26cd8bdba61fd999edd0a92fa9eb9585774de9bf51bfbe obs-deps
[ -d obs-studio ] || git clone -q --depth 1 -b 33.0.3 https://github.com/obsproject/obs-studio obs-studio
