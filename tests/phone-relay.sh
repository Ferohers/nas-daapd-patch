#!/bin/sh
# Play the NAS library in iPhone Music via the Mac-oracle relay.
# Usage: tests/phone-relay.sh [NAS_HOST] [NAS_PORT]
# Requires: Home Sharing group id in out/lab/home-sharing-group (see tests/README.md),
# the Mac's own Home Sharing/Music sharing running on port 3689, and the NAS DAAP
# server reachable. Stop with Ctrl-C. Trusted LAN only.
set -eu
cd "$(dirname "$0")/.."
NAS_HOST="${1:-${FP_NAS_HOST:-192.168.1.35}}"
NAS_PORT="${2:-${FP_NAS_PORT:-3689}}"
GROUP_FILE="out/lab/home-sharing-group"
[ -s "$GROUP_FILE" ] || { echo "Missing $GROUP_FILE (Home Sharing group id)" >&2; exit 1; }
mkdir -p out/lab
[ -s out/lab/lab-id ] || uuidgen > out/lab/lab-id
GROUP=$(cat "$GROUP_FILE"); CID=$(cat out/lab/lab-id)
IP=$(ipconfig getifaddr en0 2>/dev/null || ipconfig getifaddr en1)
FP_NAS_HOST="$NAS_HOST" FP_NAS_PORT="$NAS_PORT" python3 tests/fp-proxy.py &
PROXY_PID=$!
dns-sd -P "DAAP ARM Lab" "_home-sharing._tcp,_$GROUP" local. 3691 daap-arm-lab.local. "$IP" \
  "txtvers=1" "dmv=131085" "hQ=100" "MID=0xDAA00000AABB3690" "Version=196621" \
  "iTSh Version=196624" "DvSv=3442" "DvTy=iTunes" "Machine Name=DAAP ARM Lab" \
  "OSsi=0x186B3" "iCSV=65540" "hG=$GROUP" "Database ID=DAA00000AABB3690" \
  "Machine ID=DAA00000AABB" "hC=$CID" >/dev/null 2>&1 &
DNS_PID=$!
trap 'kill $PROXY_PID $DNS_PID 2>/dev/null || true' EXIT INT TERM
echo "Relay up: DAAP ARM Lab -> proxy 3691 -> NAS $NAS_HOST:$NAS_PORT (setup via Mac 3689). Ctrl-C stops."
wait $PROXY_PID
