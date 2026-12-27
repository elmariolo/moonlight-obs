# Moonlight OBS

Plugin para **OBS 33.x (Windows x64)** que añade la fuente **Sunshine**: se conecta directamente a un
equipo con [Sunshine](https://github.com/LizardByte/Sunshine) y lleva su vídeo y audio a la escena.

Usa el mismo cliente que [moonlight-web-stream](https://github.com/MrCreativ3001/moonlight-web-stream)
(la biblioteca `moonlight-common-rust`), sin servidor web ni navegador de por medio.

## Instalar

1. Cierra OBS.
2. Descarga `moonlight-obs-windows-x64.zip` de la sección Releases y descomprímelo en `C:\ProgramData\obs-studio\plugins\`.
   Debe quedar `C:\ProgramData\obs-studio\plugins\moonlight-obs\moonlight-obs.dll`.
   (En OBS portátil: la carpeta `plugins` junto a `bin`.)
3. Abre OBS y añade una fuente **Sunshine**.

## Usar

1. Escribe la dirección del equipo y pulsa **Vincular con Sunshine**.
2. Introduce el PIN en la página de Sunshine que se indica (`https://equipo:47990/pin`).
3. Elige aplicación, resolución, FPS, bitrate y códec. Los cambios se aplican solos, reconectando.

La primera línea de las propiedades muestra el estado y el códec y decodificador reales.

## Si no va fluido

Cada 10 s el registro de OBS muestra los FPS en cada etapa: enviados por el host, recibidos,
decodificados y mostrados en OBS. La primera cifra que baja señala dónde está el problema.

- **Enviados** por debajo de lo pedido: el equipo de origen. Sunshine envía menos si la imagen no
  cambia, si el monitor tiene menos Hz o si la GPU está saturada (prueba a limitar los FPS del juego).
- **Recibidos** por debajo de enviados: la red.
- **Mostrados** por debajo de recibidos: desactiva «Baja latencia» y revisa los FPS del lienzo de OBS.

## Limitaciones

- Solo vídeo y audio estéreo: no envía teclado, ratón, mandos ni micrófono.
- Mínimo 20 FPS: la biblioteca da por perdido un fotograma que tarda más de 100 ms.
- «Automático» usa H.265 o H.264. AV1 hay que elegirlo a mano, porque no todas las GPU lo decodifican.
- Dos fuentes hacia el mismo equipo comparten la aplicación que esté abierta en él.
- La vinculación (certificado y clave privada) se guarda sin cifrar en la configuración del plugin,
  `%APPDATA%\obs-studio\plugin_config\moonlight-obs`.

## Compilar (Linux)

Requisitos: Rust (rustup), MinGW-w64, CMake, Ninja, 7z, zip, git y curl. Después: `./build.sh`.

- `core/`: Rust. Vinculación, conexión, reconexión. API C en `src/moonlight_core.h`.
- `src/`: C++. Fuente de OBS y decodificación con el FFmpeg que trae OBS.
- `test/`: pruebas con un Sunshine real en un escritorio virtual (`start-host.sh`, `pair.sh`, `run.sh`)
  y con el OBS completo en Wine (`start-obs.sh`). `run.sh` necesita `cmake -DBUILD_HARNESS=ON`.

Licencia: GPL-3.0-or-later, como los proyectos en los que se basa.
