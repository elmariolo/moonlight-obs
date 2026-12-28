# Moonlight Source

Plugin de terceros para OBS Studio 33.x (Windows x64) que añade la fuente **Sunshine**: se conecta
directamente a un equipo con [Sunshine](https://github.com/LizardByte/Sunshine) y lleva su vídeo y audio a
la escena, sin servidor web, navegador ni captura de ventana de por medio.

[English](README.md)

> **No oficial.** Este plugin no forma parte de OBS Studio ni está afiliado, respaldado o mantenido por el
> OBS Project, Moonlight o Sunshine. No pidas soporte a esos proyectos.

> **Uso de IA.** Este plugin se ha escrito casi por completo con una herramienta de programación con IA,
> Claude Code (Anthropic): el código, las pruebas automáticas, la documentación y las traducciones. El autor
> definió lo que debía hacer, informó de los problemas y lo probó en un PC real con Windows.

<img src="docs/properties.png" width="560" alt="Propiedades de la fuente: estado, dirección, puerto, vinculación, resolución, FPS, bitrate, códec y conexión">

## Instalar

1. Cierra OBS Studio.
2. Descarga `moonlight-source-windows-x64.zip` de
   [Releases](https://github.com/elmariolo/moonlight-source/releases) y descomprímelo en
   `C:\ProgramData\obs-studio\plugins\`. Debe quedar
   `C:\ProgramData\obs-studio\plugins\moonlight-source\moonlight-source.dll`.
   (En modo portátil: la carpeta `plugins` junto a `bin`.)
3. Abre OBS Studio y añade una fuente **Sunshine**.

**Si vienes de la 0.1.x:** el plugin ha cambiado de nombre. Borra la carpeta antigua
`C:\ProgramData\obs-studio\plugins\moonlight-obs`; no dejes las dos. Se conservan las escenas y la vinculación.

## Usar

1. Escribe la dirección del equipo y pulsa **Vincular con Sunshine**.
2. Introduce el PIN en la página de Sunshine (`https://equipo:47990/pin`).
3. Elige aplicación, resolución, FPS, bitrate y códec. Los cambios se aplican solos, reconectando.

La parte superior de las propiedades muestra el estado, el códec en uso y los FPS medidos.

## Si no va fluido

Cada 10 s el registro de OBS Studio muestra los FPS en cada etapa. La primera cifra que baja señala dónde mirar:

- **Enviados**: el equipo de origen. Sunshine envía menos si la imagen no cambia, si el monitor tiene menos
  Hz o si la GPU está saturada (prueba a limitar los FPS del juego).
- **Recibidos**: la red.
- **Mostrados**: desactiva «Baja latencia» y revisa los FPS del lienzo de OBS Studio.

## Limitaciones

- Solo vídeo y audio estéreo: no envía teclado, ratón, mandos ni micrófono.
- Mínimo 20 FPS.
- «Automático» usa H.265 o H.264. AV1 hay que elegirlo a mano y no se ha probado de extremo a extremo.
- Dos fuentes hacia el mismo equipo comparten la aplicación que esté abierta en él.
- El certificado y la clave privada de la vinculación se guardan sin cifrar en
  `%APPDATA%\obs-studio\plugin_config\moonlight-source`.

## Informar de un problema

Abre una [incidencia](https://github.com/elmariolo/moonlight-source/issues) con las versiones de OBS Studio y
Sunshine, qué esperabas, qué ocurrió y el registro (**Ayuda → Archivos de registro**). Revísalo antes: puede
contener direcciones y nombres locales. Puedes escribir en español o en inglés.

La compilación, la licencia y los créditos están en el [README en inglés](README.md#build-linux).
