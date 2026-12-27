#!/bin/bash
# Abre el OBS 33 completo (portátil, Wine) con el plugin instalado como en un equipo normal.
cd "$(dirname "$0")"; T=$PWD; R=$(dirname "$T"); O=$T/obs
export WINEPREFIX=$T/wine WINEDEBUG=-all DISPLAY=:78 HOME=$T/home
[ -d "$O" ] || cp -r "$R/deps/obs-win" "$O"
rm -f "$O"/bin/64bit/harness.exe; mkdir -p "$O/plugins" "$O/config/obs-studio/basic/scenes" "$O/config/obs-studio/plugin_config/moonlight-source"
rm -rf "$O/plugins/moonlight-source"; cp -r "$R/dist/moonlight-source" "$O/plugins/"
[ -n "${SIN_PLUGIN:-}" ] && rm -rf "$O/plugins/moonlight-source"
cp -r config/moonlight-source/. "$O/config/obs-studio/plugin_config/moonlight-source/"
printf '[General]\nFirstRun=true\nEnableAutoUpdates=false\nLanguage=%s\n[Video]\nRenderer=OpenGL\n[Basic]\nSceneCollection=Prueba\nSceneCollectionFile=Prueba\n' "${IDIOMA:-es-ES}" | tee "$O/config/obs-studio/global.ini" > "$O/config/obs-studio/user.ini"
cat > "$O/config/obs-studio/basic/scenes/Prueba.json" <<J
{"name":"Prueba","current_scene":"Escena","current_program_scene":"Escena","scene_order":[{"name":"Escena"}],
"sources":[{"id":"moonlight_obs_source","name":"PC de juegos","settings":{"address":"127.0.0.1","port":${PORT:-47989},"resolution":"1280x720","fps":30},"mixers":255},
{"id":"scene","name":"Escena","settings":{"items":[{"name":"PC de juegos","id":1,"visible":true,"pos":{"x":0,"y":0},"scale":{"x":1.0,"y":1.0},"bounds_type":2,"bounds":{"x":1920,"y":1080}}],"id_counter":1}}]}
J
: > obs-pids
Xvfb :78 -screen 0 1400x1000x24 >/dev/null 2>&1 & echo $! >> obs-pids
sleep 1; openbox >/dev/null 2>&1 & echo $! >> obs-pids
export WINEDLLOVERRIDES="msvcp140,msvcp140_1,msvcp140_2,vcruntime140,vcruntime140_1,msvcp140_atomic_wait=n,b"
cd "$O/bin/64bit"; wine obs64.exe --portable --multi --disable-missing-files-check >"$T/out/obs.log" 2>&1 & echo $! >> "$T/obs-pids"
