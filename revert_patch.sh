#!/bin/sh
# Revert the mt-daapd + Bonjour Database ID + playlist patch on Seagate Personal Cloud (NAS OS 4.3.19.7).
# Run AS ROOT on the NAS.
set -eu

BACKUP_DIR="/root/daapd_backup_orig"
MTDAAPD_BIN="/usr/sbin/mt-daapd"
BONJOUR_ITUNES_PY="/usr/lib/python2.7/site-packages/unicorn/network/bonjour/itunes.py"
MEDIA_ITUNES_PY="/usr/lib/python2.7/site-packages/unicorn/multimedia/itunes.py"
DAAP_SERVICE="/etc/avahi/services/daap.service"
HS_SERVICE="/etc/avahi/services/home-sharing.service"
MTDAAPD_CONF="/etc/mt-daapd.conf"
SONGS_GDB="/lacie/var/mt-daapd/songs.gdb"

if [ "$(id -u)" -ne 0 ]; then
    echo "Please run as root (e.g. sudo sh $0)" >&2
    exit 1
fi

if [ ! -d "$BACKUP_DIR" ]; then
    echo "Backup directory $BACKUP_DIR not found!" >&2
    exit 1
fi

REMOUNTED_RW=0
cleanup() {
    sync
    if [ "$REMOUNTED_RW" -eq 1 ]; then
        mount -o remount,ro / 2>/dev/null || true
    fi
}
trap cleanup EXIT

if ! touch /usr/sbin/.daapd_rw_test 2>/dev/null; then
    mount -o remount,rw /
    REMOUNTED_RW=1
else
    rm -f /usr/sbin/.daapd_rw_test
fi

# Stop mt-daapd
if command -v ngc >/dev/null 2>&1; then
    ngc -d mt-daapd 2>/dev/null || true
fi
killall mt-daapd 2>/dev/null || true
sleep 1

# Restore original files
[ -e "$BACKUP_DIR/mt-daapd" ]             && cp -p "$BACKUP_DIR/mt-daapd" "$MTDAAPD_BIN" && echo "Restored $MTDAAPD_BIN"
[ -e "$BACKUP_DIR/bonjour_itunes.py" ]    && cp -p "$BACKUP_DIR/bonjour_itunes.py" "$BONJOUR_ITUNES_PY" && echo "Restored $BONJOUR_ITUNES_PY"
[ -e "$BACKUP_DIR/multimedia_itunes.py" ] && cp -p "$BACKUP_DIR/multimedia_itunes.py" "$MEDIA_ITUNES_PY" && echo "Restored $MEDIA_ITUNES_PY"
[ -e "$BACKUP_DIR/daap.service" ]         && cp -p "$BACKUP_DIR/daap.service" "$DAAP_SERVICE" && echo "Restored $DAAP_SERVICE"
if [ -e "$BACKUP_DIR/home-sharing.service" ]; then
    cp -p "$BACKUP_DIR/home-sharing.service" "$HS_SERVICE" && echo "Restored $HS_SERVICE"
else
    rm -f "$HS_SERVICE" && echo "Removed $HS_SERVICE"
fi
[ -e "$BACKUP_DIR/mt-daapd.conf" ]        && cp -p "$BACKUP_DIR/mt-daapd.conf" "$MTDAAPD_CONF" && echo "Restored $MTDAAPD_CONF"

rm -f "$SONGS_GDB"
if [ -e "$BACKUP_DIR/songs.gdb" ]; then
    cp -p "$BACKUP_DIR/songs.gdb" "$SONGS_GDB"
    echo "Restored $SONGS_GDB"
fi

PYTHON_BIN="python2.7"
if ! command -v "$PYTHON_BIN" >/dev/null 2>&1; then
    PYTHON_BIN="python"
fi
"$PYTHON_BIN" -m py_compile "$BONJOUR_ITUNES_PY" "$MEDIA_ITUNES_PY"
"$PYTHON_BIN" -OO -m py_compile "$BONJOUR_ITUNES_PY" "$MEDIA_ITUNES_PY" 2>/dev/null || \
    "$PYTHON_BIN" -O -m py_compile "$BONJOUR_ITUNES_PY" "$MEDIA_ITUNES_PY"

if command -v ngc >/dev/null 2>&1; then
    ngc -u mt-daapd || "$MTDAAPD_BIN" -d 1 -m -c "$MTDAAPD_CONF"
else
    "$MTDAAPD_BIN" -d 1 -m -c "$MTDAAPD_CONF"
fi

echo "Reverted mt-daapd patch to original factory files."
