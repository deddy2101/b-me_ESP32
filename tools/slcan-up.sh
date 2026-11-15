#!/usr/bin/env bash
# Collega l'ESP32 (firmware in modalità slcan) come interfaccia SocketCAN.
#   sudo tools/slcan-up.sh [/dev/ttyUSB0] [can0] [S2]
# S2 = 50 kbit/s (B-CAN), S4 = 125k, S6 = 500k (C-CAN). Il bus (B/C) si sceglie prima dalla
# console monitor con "bus b" / "bus c", poi "slcan".
# Poi: candump -l can0   |   cansniffer -c can0   |   SavvyCAN (SocketCAN, can0)
# Per staccare: sudo tools/slcan-up.sh down [can0]
set -euo pipefail

if [[ "${1:-}" == "down" ]]; then
    IF="${2:-can0}"
    ip link set "$IF" down 2>/dev/null || true
    pkill -f "slcand.*$IF" || true
    exit 0
fi

TTY="${1:-/dev/ttyUSB0}"
IF="${2:-can0}"
SPEED="${3:-S2}"

command -v slcand >/dev/null || { echo "manca slcand: sudo apt install can-utils"; exit 1; }
modprobe slcan
# -o apre il canale ("O": il firmware apre in listen-only se "slcan tx" è off)
# -c chiude all'uscita, -s velocità CAN, -S baud seriale
slcand -o -c -"${SPEED,,}" -S 921600 "$TTY" "$IF"
sleep 0.5
ip link set "$IF" up
ip -details link show "$IF"
