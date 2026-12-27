#!/bin/bash
# Compila el plugin para Windows x64 y deja en dist/ la carpeta y el ZIP para instalar.
set -euo pipefail
cd "$(dirname "$0")"
[ -f "$HOME/.cargo/env" ] && . "$HOME/.cargo/env"
./fetch-deps.sh
(cd core && cargo build --release --locked --target x86_64-pc-windows-gnu)
cmake -S . -B build -G Ninja -DCMAKE_TOOLCHAIN_FILE=cmake/mingw.cmake -DCMAKE_BUILD_TYPE=Release
cmake --build build
rm -rf dist
out=dist/moonlight-source
mkdir -p "$out"
cp build/moonlight-source.dll "$out/"
cp -r data LICENSE "$out/"
(cd dist && zip -qr moonlight-source-windows-x64.zip moonlight-source)
echo "Listo: $PWD/$out y dist/moonlight-source-windows-x64.zip"
