#!/bin/bash
# Arranca un Sunshine real y aislado (escritorio virtual y tono de 440 Hz) para las pruebas.
cd "$(dirname "$0")"; T=$PWD
export HOME=$T/home XDG_RUNTIME_DIR=$T/run DISPLAY=:77 PULSE_SERVER=unix:$T/run/pulse.sock
unset WAYLAND_DISPLAY DBUS_SESSION_BUS_ADDRESS
mkdir -p "$HOME/.config/sunshine" "$XDG_RUNTIME_DIR"; chmod 700 "$XDG_RUNTIME_DIR"; : > pids
run() { log=$1; shift; "$@" >"$log" 2>&1 & echo $! >> pids; }
run xvfb.log Xvfb :77 -screen 0 1280x720x24 +extension RANDR
run pulse.log pulseaudio -n --daemonize=no --exit-idle-time=-1 --use-pid-file=no \
  -L "module-native-protocol-unix socket=$T/run/pulse.sock auth-anonymous=1" \
  -L "module-null-sink sink_name=salida rate=48000"
sleep 2
# PORT cambia el puerto base de Sunshine. FPS=120 cambia el ritmo de la imagen; FPS=0 la deja fija.
[ "${FPS:-60}" = 0 ] || run ffplay.log ffplay -nostats -loglevel error -noborder -left 0 -top 0 -f lavfi -i "testsrc2=size=${SIZE:-1280x720}:rate=${FPS:-60}"
run tone.log ffmpeg -nostdin -loglevel error -re -f lavfi -i "sine=frequency=440:sample_rate=48000" -ac 2 -f pulse -device salida tono
cat > "$HOME/.config/sunshine/sunshine.conf" <<C
port = ${PORT:-47989}
encoder = software
capture = x11
sw_preset = ultrafast
upnp = disabled
origin_web_ui_allowed = pc
min_log_level = info
C
cat > "$HOME/.config/sunshine/apps.json" <<C
{"env": {}, "apps": [{"name": "Desktop"}, {"name": "Otra app"}]}
C
S=$T/sunshine/usr/bin/sunshine
"$S" --creds prueba prueba >creds.log 2>&1
run sunshine.log "$S" "$HOME/.config/sunshine/sunshine.conf"
sleep 5; tail -25 sunshine.log
