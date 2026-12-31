#!/bin/sh
# Car-side clean stopper for native Tesla MCU2 Wired CarPlay
# Usage:
#   sh /home/thirdparty/carplay/scripts/stop-carplay.sh [--umount-icon]

set -eu

PERSIST="/home/thirdparty/carplay"
RUN="/run/thirdparty/carplay"
PIDFILE="$RUN/carplayd.pid"

if [ -f "$PIDFILE" ]; then
    PID=$(cat "$PIDFILE" 2>/dev/null || true)
    if [ -n "$PID" ] && kill -0 "$PID" 2>/dev/null; then
        echo "[carplay] Sending SIGTERM to carplayd (PID=$PID)..."
        kill -TERM "$PID" 2>/dev/null || true
        # Wireless has an access point and firewall rules to take down: normally a second or two.
        n=0
        while kill -0 "$PID" 2>/dev/null && [ "$n" -lt 40 ]; do
            n=$((n + 1))
            sleep 0.3
        done
        if kill -0 "$PID" 2>/dev/null; then
            kill -KILL "$PID" 2>/dev/null || true
        fi
    fi
    rm -f "$PIDFILE"
fi

# Belt-and-suspenders AudiodService rollback (only if media1bridge is NOT running)
if ! grep -q "^run" /service/media1bridge/supervise/stat 2>/dev/null; then
    dbus-send --system --type=method_call \
        --dest=com.tesla.AudiodService /AudiodService \
        com.tesla.AudiodService.stream string:"audio-manager" string:"disable chromium1" \
        >/dev/null 2>&1 || \
    dbus-send --system --type=method_call \
        --dest=com.tesla.AudiodService /AudiodService \
        com.tesla.AudiodService.stream string:"audio-manager" string:"disable chromium" \
        >/dev/null 2>&1 || true
    dbus-send --system --type=method_call \
        --dest=com.tesla.AudiodService /AudiodService \
        com.tesla.AudiodService.stream string:"audio-manager" string:"disable chromium-voice" \
        >/dev/null 2>&1 || true
fi

if [ "${1:-}" = "--umount-icon" ]; then
    sh "$PERSIST/scripts/mount-webapp.sh" umount
fi

echo "[carplay] STOPPED cleanly"
