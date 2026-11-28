#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
set -euo pipefail

cd "$(dirname "$0")"
BRIDGE="./build/medpro_bridge"

LOG_OPEN="$(mktemp)"
LOG_AUTH="$(mktemp)"
cleanup() {
    if [[ -n "${PID_OPEN:-}" ]]; then kill "${PID_OPEN}" 2>/dev/null || true; fi
    if [[ -n "${PID_AUTH:-}" ]]; then kill "${PID_AUTH}" 2>/dev/null || true; fi
    rm -f "${LOG_OPEN}" "${LOG_AUTH}"
}
trap cleanup EXIT

# Launch open --mock instance with custom OSC prefix, title, and UDP discovery port
"${BRIDGE}" --mock --bind 127.0.0.1 --http-port 0 --osc-port 0 --discover-port 39532 \
    --osc-prefix /mygame --service-type _mygame._tcp \
    --title "My Sega Dev Bridge" --no-mdns >"${LOG_OPEN}" 2>&1 &
PID_OPEN=$!

READY_LINE=""
for _ in $(seq 1 40); do
    if grep -q "^READY " "${LOG_OPEN}"; then
        READY_LINE="$(grep "^READY " "${LOG_OPEN}" | head -n1)"
        break
    fi
    sleep 0.05
done
test -n "${READY_LINE}" || { cat "${LOG_OPEN}"; exit 1; }

HTTP_PORT="$(echo "${READY_LINE}" | sed -n 's/.*http=\([0-9]*\).*/\1/p')"
OSC_PORT="$(echo "${READY_LINE}" | sed -n 's/.*osc=\([0-9]*\).*/\1/p')"
DISC_PORT="$(echo "${READY_LINE}" | sed -n 's/.*discover=\([0-9]*\).*/\1/p')"

# Launch token-protected --mock instance
"${BRIDGE}" --mock --bind 127.0.0.1 --http-port 0 --osc-port 0 --discover-port 0 \
    --no-mdns --token s3cr3t >"${LOG_AUTH}" 2>&1 &
PID_AUTH=$!

AUTH_LINE=""
for _ in $(seq 1 40); do
    if grep -q "^READY " "${LOG_AUTH}"; then
        AUTH_LINE="$(grep "^READY " "${LOG_AUTH}" | head -n1)"
        break
    fi
    sleep 0.05
done
test -n "${AUTH_LINE}" || { cat "${LOG_AUTH}"; exit 1; }

AUTH_HTTP_PORT="$(echo "${AUTH_LINE}" | sed -n 's/.*http=\([0-9]*\).*/\1/p')"

python3 ./smoke_client.py \
    --http-port "${HTTP_PORT}" \
    --osc-port "${OSC_PORT}" \
    --osc-prefix "/mygame" \
    --discover-port "${DISC_PORT}" \
    --auth-http-port "${AUTH_HTTP_PORT}" \
    --token s3cr3t \
    --title "My Sega Dev Bridge"
