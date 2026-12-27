#!/bin/bash
# Detiene solo los procesos que arrancó start-host.sh.
cd "$(dirname "$0")"; tac pids | while read -r p; do kill "$p" 2>/dev/null; done; : > pids
