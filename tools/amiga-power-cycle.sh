#!/bin/bash
# Power-cycle the Apollo 6000 via Home Assistant, for autonomous recovery
# from a hard hang (Maggie lock-up: process alive, Break ignored, agent mute).
#
# RULE OF USE (from the owner, 2026-08-18): only when a session that WAS
# working stopped responding. Never as a cold start — the machine may be
# switched off deliberately or in use by someone else.
#
# The guard below enforces the observable half of that rule mechanically:
# if amiagent answers on TCP, this script refuses.
#
# LEARNED 2026-08-18: a TCP accept is NOT proof of life. A zombie holding
# the blitter starves DOS while amiagent still accepts connections — a
# "Wait 35" sat unfinished for four minutes with the port open. When MCP
# commands stall like that, the machine IS hung and --force is the correct
# path, not a shortcut. The "I had a live session"
# half is the caller's judgement.
set -u
HA=http://192.168.0.10:8123
ENTITY=switch.office_reine_power_strip_output_2
# 2026-08-26: the rig moved to .229. The guard and the recovery poll both
# tested .163 long after the move, so the guard could never see the machine
# alive and the poll could never see it come back -- the script reported
# "needs a human" on a recovery that had already worked.
AMIGA=192.168.0.229
PORT=7846
TOKEN_FILE=~/.config/amiga-power/token

[ -r "$TOKEN_FILE" ] || { echo "no token at $TOKEN_FILE"; exit 2; }
TOKEN=$(cat "$TOKEN_FILE")

agent_up() { nc -z -w 3 "$AMIGA" "$PORT" >/dev/null 2>&1; }

ha() {  # ha <service>
    curl -s -m 15 -X POST \
        -H "Authorization: Bearer $TOKEN" -H "Content-Type: application/json" \
        -d "{\"entity_id\":\"$ENTITY\"}" \
        "$HA/api/services/switch/$1" >/dev/null
}

if [ "${1:-}" != "--force" ] && agent_up; then
    echo "REFUSING: amiagent answers on $AMIGA:$PORT — the Amiga is alive."
    echo "Power-cycling a working machine loses whatever it is doing."
    exit 1
fi

echo "amiagent is mute; power-cycling $ENTITY"
ha turn_off || { echo "HA turn_off failed"; exit 3; }
sleep 12
ha turn_on  || { echo "HA turn_on failed"; exit 3; }
echo "power back on, waiting for amiagent (up to 240 s)"

t=0
while [ $t -lt 240 ]; do
    sleep 10; t=$((t+10))
    if agent_up; then echo "amiagent answered after ${t}s"; exit 0; fi
done
echo "still no amiagent after ${t}s — needs a human"
exit 4
