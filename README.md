# Moonlight Source

A third-party plugin for OBS Studio 33.x (Windows x64) that adds a **Sunshine** source: it connects
directly to a computer running [Sunshine](https://github.com/LizardByte/Sunshine) and brings its video
and audio into your scene. No web server, browser or window capture in between.

[Español](README.es.md)

> **Unofficial.** This plugin is not part of OBS Studio and is not affiliated with, endorsed by or
> supported by the OBS Project, Moonlight or Sunshine. Please don't ask those projects for support.

> **AI disclosure.** This plugin was written almost entirely with an AI coding tool, Claude Code
> (Anthropic): the code, the automated tests, the documentation and the translations. The author defined
> what it should do, reported problems and tested it on a real Windows PC.

<img src="docs/properties.png" width="560" alt="Source properties: connection status, address, port, pairing, resolution, FPS, bitrate, codec and connection options">

## Install

1. Close OBS Studio.
2. Download `moonlight-source-windows-x64.zip` from
   [Releases](https://github.com/elmariolo/moonlight-source/releases) and extract it into
   `C:\ProgramData\obs-studio\plugins\`. You should end up with
   `C:\ProgramData\obs-studio\plugins\moonlight-source\moonlight-source.dll`.
   (Portable mode: the `plugins` folder next to `bin`.)
3. Open OBS Studio and add a **Sunshine** source.

**Updating from 0.1.x:** the plugin was renamed. Delete the old
`C:\ProgramData\obs-studio\plugins\moonlight-obs` folder; don't keep both. Your scenes and pairing are kept.

## Use

1. Enter the computer's address and press **Pair with Sunshine**.
2. Enter the PIN on the Sunshine page (`https://computer:47990/pin`).
3. Choose application, resolution, FPS, bitrate and codec. Changes apply by reconnecting automatically.

The top of the properties window shows the connection status, the codec in use and the measured FPS.

## If it isn't smooth

Every 10 s the OBS Studio log shows the FPS at each stage. The first number that drops tells you where to look:

- **Sent** (`enviados`): the source computer. Sunshine sends fewer frames if the image doesn't change, the
  monitor has a lower refresh rate or the GPU is saturated (try limiting the game's FPS).
- **Received** (`recibidos`): the network.
- **Shown** (`mostrados`): turn off "Low latency" and check the canvas FPS in OBS Studio.

## Limitations

- Video and stereo audio only: no keyboard, mouse, gamepad or microphone.
- 20 FPS minimum.
- "Automatic" uses H.265 or H.264. AV1 must be chosen by hand and hasn't been tested end to end.
- Two sources pointing to the same computer share the application running on it.
- The pairing certificate and private key are stored unencrypted in
  `%APPDATA%\obs-studio\plugin_config\moonlight-source`.

## Report a problem

Open an [issue](https://github.com/elmariolo/moonlight-source/issues) with your OBS Studio and Sunshine
versions, what you expected, what happened, and the log (**Help → Log Files**). Check the log first: it
can contain local addresses and names. English and Spanish are both fine.

## Build (Linux)

Requires Rust (rustup), MinGW-w64, CMake, Ninja, 7z, zip, git and curl. Then run `./build.sh`.

- `core/`: Rust. Pairing, connection and reconnection. C API in `src/moonlight_core.h`.
- `src/`: C++. The source itself, and decoding with the FFmpeg that ships with OBS Studio.
- `test/`: tests against a real Sunshine on a virtual desktop (`start-host.sh`, `pair.sh`, `run.sh`) and
  with the full application under Wine (`start-obs.sh`). `run.sh` needs `cmake -DBUILD_HARNESS=ON`.

## License and credits

[GPL-3.0-or-later](LICENSE). Based on the client library used by
[moonlight-web-stream](https://github.com/MrCreativ3001/moonlight-web-stream), `moonlight-common-rust`.
OBS, Moonlight and Sunshine are names of their respective projects, used here only to describe compatibility.
