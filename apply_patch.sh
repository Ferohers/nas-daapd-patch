#!/bin/sh
# Apply the patched mt-daapd + mDNS Database ID + M3U/M3U8/PLS/XSPF playlist fix
# on Seagate Personal Cloud (NAS OS 4.3.19.7).
# Run AS ROOT on the NAS.
set -eu

SCRIPT_DIR="$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)"
NEW_BIN="${1:-$SCRIPT_DIR/mt-daapd}"
# Optional: Home Sharing group id (UUID) advertisers the library to iPhone Music.
# Pass as $2 or HS_GROUP_ID env; empty skips the Home Sharing advertisement.
HS_GROUP_ID="${HS_GROUP_ID:-${2:-}}"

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

if [ ! -f "$NEW_BIN" ]; then
    echo "Patched binary not found at: $NEW_BIN" >&2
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

# 1. Back up original factory files (never overwrite existing originals)
mkdir -p "$BACKUP_DIR"
[ -e "$BACKUP_DIR/mt-daapd" ]            || cp -p "$MTDAAPD_BIN" "$BACKUP_DIR/mt-daapd"
[ -e "$BACKUP_DIR/bonjour_itunes.py" ]   || cp -p "$BONJOUR_ITUNES_PY" "$BACKUP_DIR/bonjour_itunes.py"
[ -e "$BACKUP_DIR/multimedia_itunes.py" ] || cp -p "$MEDIA_ITUNES_PY" "$BACKUP_DIR/multimedia_itunes.py"
[ -e "$BACKUP_DIR/mt-daapd.conf" ]       || cp -p "$MTDAAPD_CONF" "$BACKUP_DIR/mt-daapd.conf"
if [ ! -e "$BACKUP_DIR/daap.service" ]; then
    if [ -e "/tmp/daap.service.bak" ]; then
        cp -p "/tmp/daap.service.bak" "$BACKUP_DIR/daap.service"
    elif [ -e "$DAAP_SERVICE" ]; then
        cp -p "$DAAP_SERVICE" "$BACKUP_DIR/daap.service"
    fi
fi
if [ -e "$HS_SERVICE" ] && [ ! -e "$BACKUP_DIR/home-sharing.service" ]; then
    cp -p "$HS_SERVICE" "$BACKUP_DIR/home-sharing.service"
fi
if [ -e "$SONGS_GDB" ] && [ ! -e "$BACKUP_DIR/songs.gdb" ]; then
    cp -p "$SONGS_GDB" "$BACKUP_DIR/songs.gdb"
fi
echo "Originals safely backed up in $BACKUP_DIR"

# 2. Smoke-test new binary before stopping service
chmod 755 "$NEW_BIN"
if ! "$NEW_BIN" -h 2>&1 | grep -q "Usage:"; then
    echo "ERROR: $NEW_BIN failed self-check!" >&2
    exit 1
fi

# 3. Stop running mt-daapd cleanly
if command -v ngc >/dev/null 2>&1; then
    ngc -d mt-daapd 2>/dev/null || true
fi
if [ -f /var/run/mt-daapd.pid ]; then
    OLD_PID="$(cat /var/run/mt-daapd.pid 2>/dev/null || true)"
    if [ -n "$OLD_PID" ] && kill -0 "$OLD_PID" 2>/dev/null; then
        kill "$OLD_PID" 2>/dev/null || true
        sleep 2
        kill -9 "$OLD_PID" 2>/dev/null || true
    fi
fi
killall mt-daapd 2>/dev/null || true
sleep 1

# 4. Install patched mt-daapd binary
cp "$NEW_BIN" "${MTDAAPD_BIN}.new"
chmod 755 "${MTDAAPD_BIN}.new"
mv -f "${MTDAAPD_BIN}.new" "$MTDAAPD_BIN"
echo "Installed patched $MTDAAPD_BIN"

# 5. Ensure /lacie/var/mt-daapd exists, remove old songs.gdb & any stray share songs.gdb
mkdir -p "$(dirname "$SONGS_GDB")"
rm -f "$SONGS_GDB" /media/internal_*/shares/*/data/songs.gdb 2>/dev/null || true

# 6. Patch Unicorn Bonjour iTunes module to persist Database ID in daap.service
PYTHON_BIN="python2.7"
if ! command -v "$PYTHON_BIN" >/dev/null 2>&1; then
    PYTHON_BIN="python"
fi

"$PYTHON_BIN" - << 'PYEOF'
p = "/usr/lib/python2.7/site-packages/unicorn/network/bonjour/itunes.py"
with open(p, "r") as f:
    s = f.read()

if "Database ID=" not in s:
    old_txt = "        <txt-record>Machine ID=%s</txt-record>"
    new_txt = "        <txt-record>Database ID=%s</txt-record>\n        <txt-record>Machine ID=%s</txt-record>"
    assert old_txt in s, "Machine ID line not found in bonjour/itunes.py"
    s = s.replace(old_txt, new_txt, 1)

    old_fmt = "DAAP_AVAHI_SERVICE_CONTENT % (mac_uid, network_config.hostname),"
    new_fmt = "DAAP_AVAHI_SERVICE_CONTENT % (mac_uid, mac_uid, network_config.hostname),"
    assert old_fmt in s, "format tuple not found in bonjour/itunes.py"
    s = s.replace(old_fmt, new_fmt, 1)

    with open(p, "w") as f:
        f.write(s)
    print("Patched " + p)
else:
    print("Already patched: " + p)
PYEOF

# 7. Patch Unicorn multimedia iTunes module to persist process_m3u 1 and keep db_folder across force_rescan
"$PYTHON_BIN" - << 'PYEOF'
p = "/usr/lib/python2.7/site-packages/unicorn/multimedia/itunes.py"
with open(p, "r") as f:
    s = f.read()

changed = False
old_line = "'process_m3u':      0,"
new_line = "'process_m3u':      1,"
if old_line in s:
    s = s.replace(old_line, new_line, 1)
    changed = True
elif new_line not in s:
    raise RuntimeError("process_m3u line not found in multimedia/itunes.py")

old_rescan = "    try:\n        shutil.rmtree(module.db_folder)\n    except:\n        pass"
new_rescan = "    try:\n        shutil.rmtree(module.db_folder)\n    except:\n        pass\n    try:\n        if module.db_folder and not os.path.isdir(module.db_folder):\n            os.makedirs(module.db_folder)\n    except:\n        pass"
if "os.makedirs(module.db_folder)" not in s and old_rescan in s:
    s = s.replace(old_rescan, new_rescan, 1)
    changed = True

if changed:
    with open(p, "w") as f:
        f.write(s)
    print("Patched " + p)
else:
    print("Already patched: " + p)
PYEOF

"$PYTHON_BIN" -m py_compile "$BONJOUR_ITUNES_PY" "$MEDIA_ITUNES_PY"
"$PYTHON_BIN" -OO -m py_compile "$BONJOUR_ITUNES_PY" "$MEDIA_ITUNES_PY" 2>/dev/null || \
    "$PYTHON_BIN" -O -m py_compile "$BONJOUR_ITUNES_PY" "$MEDIA_ITUNES_PY"

# 8. Update live /etc/avahi/services/daap.service and /etc/mt-daapd.conf immediately
"$PYTHON_BIN" - << 'PYEOF'
import re
p = "/etc/avahi/services/daap.service"
with open(p, "r") as f:
    s = f.read()
if "Database ID=" not in s:
    m = re.search(r"<txt-record>Machine ID=([^<]+)</txt-record>", s)
    assert m, "Machine ID not found in daap.service"
    mid = m.group(1)
    s = s.replace(
        "<txt-record>Machine ID=%s</txt-record>" % mid,
        "<txt-record>Database ID=%s</txt-record>\n        <txt-record>Machine ID=%s</txt-record>" % (mid, mid),
        1,
    )
    with open(p, "w") as f:
        f.write(s)
    print("Updated " + p)
else:
    print("Already updated: " + p)

c = "/etc/mt-daapd.conf"
with open(c, "r") as f:
    cs = f.read()
cs_new = re.sub(r"^process_m3u\s+0\b", "process_m3u 1", cs, flags=re.M)
if cs_new != cs:
    with open(c, "w") as f:
        f.write(cs_new)
    print("Updated " + c)
else:
    print("Already updated: " + c)
PYEOF

# 8b. Home Sharing advertisement (iPhone Music picker lists only _home-sharing services)
if [ -n "$HS_GROUP_ID" ]; then
    HS_GROUP_ID="$HS_GROUP_ID" "$PYTHON_BIN" - << 'PYEOF'
import os, re, socket, uuid
from xml.sax.saxutils import escape
group = os.environ["HS_GROUP_ID"].strip()
assert re.match(r"^[0-9a-fA-F]{8}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{12}$", group), "bad Home Sharing group id: %r" % group
group = str(uuid.UUID(group))
with open("/etc/avahi/services/daap.service", "r") as f:
    s = f.read()
m_mn = re.search(r"<txt-record>Machine Name=([^<]+)</txt-record>", s)
m_nm = re.search(r"<name[^>]*>([^<]+)</name>", s)
name = (m_mn.group(1) if m_mn else (m_nm.group(1) if m_nm else socket.gethostname())).strip()
if "%h" in name:
    name = name.replace("%h", socket.gethostname().split(".")[0])
m_port = re.search(r"<port>([^<]+)</port>", s)
port = m_port.group(1).strip() if m_port else "3689"
m_mid = re.search(r"<txt-record>Machine ID=([^<]+)</txt-record>", s)
assert m_mid, "Machine ID not found in /etc/avahi/services/daap.service"
mid = m_mid.group(1).strip()
cid_path = "/root/daapd_backup_orig/home-sharing-client-id"
if os.path.exists(cid_path):
    with open(cid_path, "r") as f:
        cid = f.read().strip()
else:
    cid = str(uuid.uuid4())
    with open(cid_path, "w") as f:
        f.write(cid + "\n")
txt = ["txtvers=1", "dmv=131085", "hQ=100", "MID=0x%s%s" % (mid, port),
       "Version=196621", "iTSh Version=196624", "DvSv=3442", "DvTy=iTunes",
       "Machine Name=%s" % name, "OSsi=0x186B3", "iCSV=65540", "hG=%s" % group,
       "Database ID=%s" % mid, "Machine ID=%s" % mid, "hC=%s" % cid]
records = "\n".join("        <txt-record>%s</txt-record>" % escape(t) for t in txt)
content = """<?xml version="1.0" standalone='no'?><!DOCTYPE service-group SYSTEM "avahi-service.dtd">
<service-group>
    <name>%s</name>
    <service>
        <type>_home-sharing._tcp</type>
        <subtype>_%s._sub._home-sharing._tcp</subtype>
        <port>%s</port>
%s
    </service>
</service-group>
""" % (escape(name), group, port, records)
with open("/etc/avahi/services/home-sharing.service", "w") as f:
    f.write(content)
print("Wrote /etc/avahi/services/home-sharing.service for %s (group %s)" % (name, group))
PYEOF
else
    echo "No Home Sharing group id given; skipping _home-sharing advertisement (iPhone Music will not list this library)."
fi

# 9. Start patched mt-daapd
if command -v ngc >/dev/null 2>&1; then
    ngc -u mt-daapd || "$MTDAAPD_BIN" -d 1 -m -c "$MTDAAPD_CONF"
else
    "$MTDAAPD_BIN" -d 1 -m -c "$MTDAAPD_CONF"
fi

sleep 3
echo "=== Process check ==="
ps aux | grep mt-daapd | grep -v grep || true
echo "=== Recent mt-daapd.log ==="
tail -n 20 /var/log/mt-daapd.log || true
echo "Patch applied successfully. Run revert_patch.sh to roll back at any time."
