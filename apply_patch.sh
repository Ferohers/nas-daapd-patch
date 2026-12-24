#!/bin/sh
# Apply the patched mt-daapd + mDNS Database ID + M3U/M3U8/PLS/XSPF playlist fix
# on Seagate Personal Cloud (NAS OS 4.3.19.7).
# Run AS ROOT on the NAS.
set -eu

SCRIPT_DIR="$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)"
NEW_BIN="${1:-$SCRIPT_DIR/mt-daapd}"
# Optional: Home Sharing group id (UUID) advertises the library to iPhone Music.
# Pass as $2 or HS_GROUP_ID env; empty skips the per-account Avahi advertisement.
HS_GROUP_ID="${HS_GROUP_ID:-${2:-}}"
# Optional: set HS_WILDCARD=1 to install the wildcard mDNS responder instead of
# per-account Avahi home-sharing*.service files (no per-account UUID required).
HS_WILDCARD="${HS_WILDCARD:-0}"
# Optional: HS_PLAIN_DAAP=0|1 controls legacy _daap._tcp (daap.service).
# Default: 0 (off) when HS_WILDCARD=1 so Home Sharing is the default without
# macOS dual-mount; 1 (on) otherwise for backwards compatibility.
if [ -z "${HS_PLAIN_DAAP+x}" ]; then
    if [ "$HS_WILDCARD" = "1" ]; then
        HS_PLAIN_DAAP="0"
    else
        HS_PLAIN_DAAP="1"
    fi
fi
HS_LAN_IP="${HS_LAN_IP:-}"
DAAP_DISABLE_FLAG="/etc/daap-disable-avahi"

BACKUP_DIR="/root/daapd_backup_orig"
MTDAAPD_BIN="/usr/sbin/mt-daapd"
BONJOUR_ITUNES_PY="/usr/lib/python2.7/site-packages/unicorn/network/bonjour/itunes.py"
MEDIA_ITUNES_PY="/usr/lib/python2.7/site-packages/unicorn/multimedia/itunes.py"
DAAP_SERVICE="/etc/avahi/services/daap.service"
HS_SERVICE="/etc/avahi/services/home-sharing.service"
MTDAAPD_CONF="/etc/mt-daapd.conf"
SONGS_GDB="/lacie/var/mt-daapd/songs.gdb"
WILDCARD_DIR="/usr/local/lib/daapd-wildcard"
WILDCARD_DST="$WILDCARD_DIR/wildcard-mdns.py"
WILDCARD_RUN="$WILDCARD_DIR/run-wildcard.sh"
WILDCARD_CONF="/etc/wildcard-mdns.conf"
WILDCARD_PID="/var/run/wildcard-mdns.pid"
WILDCARD_LOG="/var/log/wildcard-mdns.log"
WILDCARD_INITNG="/etc/initng/wildcard-mdns.i"
DEFAULT_RUNLEVEL="/etc/initng/runlevel/default.runlevel"
WILDCARD_SRC=""

if [ "$HS_WILDCARD" = "1" ]; then
    if [ -f "$SCRIPT_DIR/wildcard-mdns.py" ]; then
        WILDCARD_SRC="$SCRIPT_DIR/wildcard-mdns.py"
    elif [ -f "$SCRIPT_DIR/tests/wildcard-mdns.py" ]; then
        WILDCARD_SRC="$SCRIPT_DIR/tests/wildcard-mdns.py"
    else
        echo "ERROR: HS_WILDCARD=1 set, but wildcard-mdns.py not found next to $0" >&2
        exit 1
    fi
fi

stop_wildcard() {
    if command -v ngc >/dev/null 2>&1; then
        ngc -d wildcard-mdns 2>/dev/null || true
        ngc -z wildcard-mdns 2>/dev/null || true
    fi
    if [ -f "$DEFAULT_RUNLEVEL" ] && grep -qx "wildcard-mdns" "$DEFAULT_RUNLEVEL"; then
        grep -vx "wildcard-mdns" "$DEFAULT_RUNLEVEL" > "${DEFAULT_RUNLEVEL}.tmp" && mv -f "${DEFAULT_RUNLEVEL}.tmp" "$DEFAULT_RUNLEVEL"
    fi
    rm -f "$WILDCARD_INITNG"
    if [ -f "$WILDCARD_PID" ]; then
        WPID="$(cat "$WILDCARD_PID" 2>/dev/null || true)"
        if [ -n "$WPID" ] && kill -0 "$WPID" 2>/dev/null; then
            kill "$WPID" 2>/dev/null || true
            sleep 1
            kill -9 "$WPID" 2>/dev/null || true
        fi
        rm -f "$WILDCARD_PID"
    fi
    for cmdf in /proc/[0-9]*/cmdline; do
        [ -r "$cmdf" ] || continue
        if tr '\0' ' ' < "$cmdf" 2>/dev/null | grep -q "[p]ython.*wildcard-mdns\.py"; then
            WPID="$(echo "$cmdf" | cut -d/ -f3)"
            if [ -n "$WPID" ] && [ "$WPID" != "$$" ]; then
                kill "$WPID" 2>/dev/null || true
            fi
        fi
    done
}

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
for hs_f in /etc/avahi/services/home-sharing.service /etc/avahi/services/home-sharing-*.service; do
    if [ -e "$hs_f" ]; then
        hs_base="$(basename "$hs_f")"
        [ -e "$BACKUP_DIR/$hs_base" ] || cp -p "$hs_f" "$BACKUP_DIR/$hs_base"
    fi
done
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

# 6. Patch Unicorn Bonjour iTunes module to persist Database ID and respect /etc/daap-disable-avahi
PYTHON_BIN="python2.7"
if ! command -v "$PYTHON_BIN" >/dev/null 2>&1; then
    PYTHON_BIN="python"
fi

"$PYTHON_BIN" - << 'PYEOF'
p = "/usr/lib/python2.7/site-packages/unicorn/network/bonjour/itunes.py"
with open(p, "r") as f:
    s = f.read()

changed = False
if "Database ID=" not in s:
    old_txt = "        <txt-record>Machine ID=%s</txt-record>"
    new_txt = "        <txt-record>Database ID=%s</txt-record>\n        <txt-record>Machine ID=%s</txt-record>"
    assert old_txt in s, "Machine ID line not found in bonjour/itunes.py"
    s = s.replace(old_txt, new_txt, 1)

    old_fmt = "DAAP_AVAHI_SERVICE_CONTENT % (mac_uid, network_config.hostname),"
    new_fmt = "DAAP_AVAHI_SERVICE_CONTENT % (mac_uid, mac_uid, network_config.hostname),"
    assert old_fmt in s, "format tuple not found in bonjour/itunes.py"
    s = s.replace(old_fmt, new_fmt, 1)
    changed = True

if "/etc/daap-disable-avahi" not in s:
    if "\nimport os\n" not in s and not s.startswith("import os\n"):
        old_imp = "from unicorn.core.module"
        assert old_imp in s, "import block not found in bonjour/itunes.py"
        s = s.replace(old_imp, "import os\n" + old_imp, 1)
    old_cond = "if not itunes_module.enabled or len(shares_set) == 0:"
    new_cond = "if not itunes_module.enabled or len(shares_set) == 0 or os.path.exists('/etc/daap-disable-avahi'):"
    assert old_cond in s, "get_service condition not found in bonjour/itunes.py"
    s = s.replace(old_cond, new_cond, 1)
    changed = True

if changed:
    with open(p, "w") as f:
        f.write(s)
    print("Patched " + p)
else:
    print("Already patched: " + p)
PYEOF

# 7. Patch Unicorn multimedia iTunes module to persist process_m3u 1 and keep db_folder across force_rescan
"$PYTHON_BIN" - << 'PYEOF'
import re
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

m_mext = re.search(r"('extensions'\s*:\s*')([^']*)(')", s)
if m_mext:
    mexts = [e.strip() for e in m_mext.group(2).split(",") if e.strip()]
    mlower = set([e.lower() for e in mexts])
    mext_changed = False
    for req_ext in (".mp4", ".m4v", ".mov"):
        if req_ext not in mlower:
            mexts.append(req_ext)
            mlower.add(req_ext)
            mext_changed = True
    if mext_changed:
        s = s[:m_mext.start(2)] + ",".join(mexts) + s[m_mext.end(2):]
        changed = True

if changed:
    with open(p, "w") as f:
        f.write(s)
    print("Patched " + p)
else:
    print("Already patched: " + p)
PYEOF

"$PYTHON_BIN" -c 'import py_compile, sys
for p in sys.argv[1:]:
    py_compile.compile(p, doraise=True)' "$BONJOUR_ITUNES_PY" "$MEDIA_ITUNES_PY"
"$PYTHON_BIN" -OO -c 'import py_compile, sys
for p in sys.argv[1:]:
    py_compile.compile(p, doraise=True)' "$BONJOUR_ITUNES_PY" "$MEDIA_ITUNES_PY" 2>/dev/null || \
    "$PYTHON_BIN" -O -c 'import py_compile, sys
for p in sys.argv[1:]:
    py_compile.compile(p, doraise=True)' "$BONJOUR_ITUNES_PY" "$MEDIA_ITUNES_PY"

# 8. Update /etc/mt-daapd.conf and legacy /etc/avahi/services/daap.service
HS_PLAIN_DAAP="$HS_PLAIN_DAAP" "$PYTHON_BIN" - << 'PYEOF'
import os, re, shutil
c = "/etc/mt-daapd.conf"
if os.path.exists(c):
    with open(c, "r") as f:
        cs = f.read()
    cs_new = re.sub(r"^process_m3u\s+0\b", "process_m3u 1", cs, flags=re.M)
    m_ext = re.search(r"^(extensions\s+)(.+)$", cs_new, flags=re.M)
    if m_ext:
        exts = [e.strip() for e in m_ext.group(2).split(",") if e.strip()]
        lower = set([e.lower() for e in exts])
        changed_ext = False
        for req_ext in (".mp4", ".m4v", ".mov"):
            if req_ext not in lower:
                exts.append(req_ext)
                lower.add(req_ext)
                changed_ext = True
        if changed_ext:
            cs_new = cs_new[:m_ext.start(2)] + ",".join(exts) + cs_new[m_ext.end(2):]
    if cs_new != cs:
        with open(c, "w") as f:
            f.write(cs_new)
        print("Updated " + c)
    else:
        print("Already updated: " + c)

plain_on = (os.environ.get("HS_PLAIN_DAAP", "1").strip() == "1")
flag = "/etc/daap-disable-avahi"
p = "/etc/avahi/services/daap.service"
bak = "/root/daapd_backup_orig/daap.service"

if plain_on:
    if os.path.exists(flag):
        os.remove(flag)
    if not os.path.exists(p) and os.path.exists(bak):
        shutil.copy2(bak, p)
        print("Restored " + p + " (legacy DAAP enabled)")
    if os.path.exists(p):
        with open(p, "r") as f:
            s = f.read()
        if "Database ID=" not in s:
            m = re.search(r"<txt-record>Machine ID=([^<]+)</txt-record>", s)
            if m:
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
    print("Legacy plain DAAP (_daap._tcp): ENABLED")
else:
    with open(flag, "w") as f:
        f.write("disabled\n")
    if os.path.exists(p):
        os.remove(p)
        print("Removed " + p + " (legacy DAAP disabled; flag " + flag + " set)")
    else:
        print("Legacy plain DAAP (_daap._tcp): DISABLED (flag " + flag + " set)")
PYEOF

# 8b. Home Sharing advertisement (iPhone Music picker lists only _home-sharing services)
if [ "$HS_WILDCARD" = "1" ]; then
    echo "Installing wildcard mDNS responder mode (HS_WILDCARD=1)..."
    stop_wildcard
    rm -f "$HS_SERVICE" /etc/avahi/services/home-sharing-*.service

    mkdir -p "$WILDCARD_DIR"
    cp "$WILDCARD_SRC" "${WILDCARD_DST}.new"
    chmod 755 "${WILDCARD_DST}.new"
    "$PYTHON_BIN" -c 'import py_compile, sys; py_compile.compile(sys.argv[1], doraise=True)' "${WILDCARD_DST}.new"
    rm -f "${WILDCARD_DST}.newc" "${WILDCARD_DST}.newo"
    mv -f "${WILDCARD_DST}.new" "$WILDCARD_DST"

    HS_GROUP_ID="$HS_GROUP_ID" HS_LAN_IP="$HS_LAN_IP" WILDCARD_CONF="$WILDCARD_CONF" "$PYTHON_BIN" - << 'PYEOF'
import os, re, socket, uuid
from xml.sax.saxutils import unescape

def detect_lan_ip():
    override = os.environ.get("HS_LAN_IP", "").strip()
    if override:
        socket.inet_aton(override)
        return override
    for target in (("224.0.0.251", 5353), ("192.0.2.1", 80)):
        s = None
        try:
            s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
            s.connect(target)
            ip = s.getsockname()[0]
            if ip and not ip.startswith("127.") and ip != "0.0.0.0":
                return ip
        except Exception:
            pass
        finally:
            if s is not None:
                s.close()
    try:
        ip = socket.gethostbyname(socket.gethostname())
        if ip and not ip.startswith("127.") and ip != "0.0.0.0":
            return ip
    except Exception:
        pass
    raise RuntimeError("Could not detect NAS LAN IPv4 address; re-run with HS_LAN_IP=<ip>")

def load_daap_identity():
    short_host = socket.gethostname().split(".")[0]
    for svc_path in ("/etc/avahi/services/daap.service", "/root/daapd_backup_orig/daap.service"):
        if os.path.exists(svc_path):
            with open(svc_path, "r") as f:
                s = f.read()
            m_mn = re.search(r"<txt-record>Machine Name=([^<]+)</txt-record>", s)
            m_nm = re.search(r"<name[^>]*>([^<]+)</name>", s)
            raw_name = (m_mn.group(1) if m_mn else (m_nm.group(1) if m_nm else short_host)).strip()
            name = unescape(raw_name, {"&apos;": "'", "&quot;": '"'})
            if "%h" in name:
                name = name.replace("%h", short_host)
            m_port = re.search(r"<port>([^<]+)</port>", s)
            port = m_port.group(1).strip() if m_port else "3689"
            m_mid = re.search(r"<txt-record>Machine ID=([^<]+)</txt-record>", s)
            if m_mid:
                return name, port, m_mid.group(1).strip(), short_host
    # Fallback: read /etc/mt-daapd.conf + NIC MAC address (same formula as Unicorn)
    name = short_host
    port = "3689"
    conf = "/etc/mt-daapd.conf"
    if os.path.exists(conf):
        with open(conf, "r") as f:
            cs = f.read()
        m_sn = re.search(r"^\s*servername\s+(.+)$", cs, re.M)
        if m_sn:
            name = m_sn.group(1).strip()
        m_pt = re.search(r"^\s*port\s+(\d+)\b", cs, re.M)
        if m_pt:
            port = m_pt.group(1).strip()
    mid = None
    net_dir = "/sys/class/net"
    if os.path.isdir(net_dir):
        for iface in sorted(os.listdir(net_dir)):
            if iface == "lo":
                continue
            addr_path = os.path.join(net_dir, iface, "address")
            if os.path.exists(addr_path):
                with open(addr_path, "r") as f:
                    mac = f.read().strip().replace(":", "").upper()
                if len(mac) == 12 and mac != "000000000000":
                    mid = mac
                    break
    if not mid:
        raise RuntimeError("Could not determine Machine ID (no daap.service or NIC MAC found)")
    return name, port, mid, short_host

name, port, mid, short_host = load_daap_identity()

cid_path = "/root/daapd_backup_orig/home-sharing-client-id"
if os.path.exists(cid_path):
    with open(cid_path, "r") as f:
        cid = f.read().strip()
else:
    cid = str(uuid.uuid4())
    with open(cid_path, "w") as f:
        f.write(cid + "\n")

raw_group = os.environ.get("HS_GROUP_ID", "").split(",")[0].strip()
if raw_group:
    assert re.match(r"^[0-9a-fA-F]{8}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{12}$", raw_group), "bad Home Sharing group id: %r" % raw_group
    group = str(uuid.UUID(raw_group))
else:
    group = "00000000-0000-0000-0000-000000000000"

lan_ip = detect_lan_ip()
mdns_host = "%s.local" % short_host

lines = [
    "# Generated by apply_patch.sh (HS_WILDCARD=1)",
    "FP_INSTANCE=%s" % name,
    "FP_HOSTNAME=%s" % mdns_host,
    "FP_MID=%s" % mid,
    "FP_DBID=%s" % mid,
    "FP_CLIENT_ID=%s" % cid,
    "FP_GROUP=%s" % group,
    "FP_PORT=%s" % port,
    "FP_IP=%s" % lan_ip,
    "FP_RATE_LIMIT=40",
]
conf_path = os.environ["WILDCARD_CONF"]
with open(conf_path, "w") as f:
    f.write("\n".join(lines) + "\n")
print("Wrote %s (instance=%s host=%s ip=%s port=%s)" % (conf_path, name, mdns_host, lan_ip, port))
PYEOF

    rm -f "$WILDCARD_PID"
    if [ -f "$WILDCARD_CONF" ]; then
        PYTHON_ABS="$(command -v "$PYTHON_BIN" 2>/dev/null || echo /usr/bin/python2.7)"
        cat > "$WILDCARD_RUN" <<WCEOF
#!/bin/sh
# Wait until mt-daapd is listening on its DAAP port before advertising (avoids
# early Connection refused, ghost listings when disabled, and boot ENODEV race).
DAAP_PORT="\$(grep '^FP_PORT=' $WILDCARD_CONF 2>/dev/null | head -n 1 | cut -d= -f2)"
case "\$DAAP_PORT" in
    ''|*[!0-9]*) DAAP_PORT=3689 ;;
esac
PORT_HEX="\$(printf '%04X' "\$DAAP_PORT")"
while ! grep -q ":\${PORT_HEX} " /proc/net/tcp /proc/net/tcp6 2>/dev/null; do
    sleep 2
done
exec $PYTHON_ABS $WILDCARD_DST --config $WILDCARD_CONF >> $WILDCARD_LOG 2>&1
WCEOF
        chmod 755 "$WILDCARD_RUN"

        if command -v ngc >/dev/null 2>&1 && [ -d /etc/initng ]; then
            cat > "$WILDCARD_INITNG" <<WCEOF
#!/sbin/itype
# Wildcard DNS-SD responder for iOS Home Sharing discovery

daemon wildcard-mdns {
	need = virtual/net avahi;
	exec daemon = $WILDCARD_RUN;
	respawn;
}
WCEOF
            chmod 644 "$WILDCARD_INITNG"
            if [ -f "$DEFAULT_RUNLEVEL" ] && ! grep -qx "wildcard-mdns" "$DEFAULT_RUNLEVEL"; then
                echo "wildcard-mdns" >> "$DEFAULT_RUNLEVEL"
            fi
            ngc -z wildcard-mdns 2>/dev/null || true
            ngc -u wildcard-mdns || true
            sleep 2
            if ngc -s 2>/dev/null | grep -q "wildcard-mdns.*DAEMON_RUNNING"; then
                echo "Wildcard mDNS responder running via InitNG (boot-persistent), log: $WILDCARD_LOG"
            else
                echo "WARNING: wildcard-mdns did not reach DAEMON_RUNNING; check $WILDCARD_LOG" >&2
                tail -n 20 "$WILDCARD_LOG" 2>/dev/null || true
            fi
        else
            nohup "$PYTHON_BIN" "$WILDCARD_DST" --config "$WILDCARD_CONF" >> "$WILDCARD_LOG" 2>&1 < /dev/null &
            echo $! > "$WILDCARD_PID"
            sleep 1
            WPID="$(cat "$WILDCARD_PID" 2>/dev/null || true)"
            if [ -n "$WPID" ] && kill -0 "$WPID" 2>/dev/null; then
                echo "Wildcard mDNS responder running (pid $WPID), log: $WILDCARD_LOG"
            else
                echo "WARNING: wildcard mDNS responder exited early; check $WILDCARD_LOG" >&2
                tail -n 20 "$WILDCARD_LOG" 2>/dev/null || true
            fi
        fi
    fi
elif [ -n "$HS_GROUP_ID" ]; then
    stop_wildcard
    HS_GROUP_ID="$HS_GROUP_ID" "$PYTHON_BIN" - << 'PYEOF'
import os, re, socket, uuid
from xml.sax.saxutils import escape, unescape
# Comma-separated list: one advertisement per account group (e.g. yours + your spouse's).
# For any-account discovery without listing UUIDs, re-run with HS_WILDCARD=1.
def load_daap_identity():
    short_host = socket.gethostname().split(".")[0]
    for svc_path in ("/etc/avahi/services/daap.service", "/root/daapd_backup_orig/daap.service"):
        if os.path.exists(svc_path):
            with open(svc_path, "r") as f:
                s = f.read()
            m_mn = re.search(r"<txt-record>Machine Name=([^<]+)</txt-record>", s)
            m_nm = re.search(r"<name[^>]*>([^<]+)</name>", s)
            raw_name = (m_mn.group(1) if m_mn else (m_nm.group(1) if m_nm else short_host)).strip()
            name = unescape(raw_name, {"&apos;": "'", "&quot;": '"'})
            if "%h" in name:
                name = name.replace("%h", short_host)
            m_port = re.search(r"<port>([^<]+)</port>", s)
            port = m_port.group(1).strip() if m_port else "3689"
            m_mid = re.search(r"<txt-record>Machine ID=([^<]+)</txt-record>", s)
            if m_mid:
                return name, port, m_mid.group(1).strip()
    name = short_host
    port = "3689"
    conf = "/etc/mt-daapd.conf"
    if os.path.exists(conf):
        with open(conf, "r") as f:
            cs = f.read()
        m_sn = re.search(r"^\s*servername\s+(.+)$", cs, re.M)
        if m_sn:
            name = m_sn.group(1).strip()
        m_pt = re.search(r"^\s*port\s+(\d+)\b", cs, re.M)
        if m_pt:
            port = m_pt.group(1).strip()
    mid = None
    net_dir = "/sys/class/net"
    if os.path.isdir(net_dir):
        for iface in sorted(os.listdir(net_dir)):
            if iface == "lo":
                continue
            addr_path = os.path.join(net_dir, iface, "address")
            if os.path.exists(addr_path):
                with open(addr_path, "r") as f:
                    mac = f.read().strip().replace(":", "").upper()
                if len(mac) == 12 and mac != "000000000000":
                    mid = mac
                    break
    if not mid:
        raise RuntimeError("Could not determine Machine ID (no daap.service or NIC MAC found)")
    return name, port, mid

groups = [g.strip() for g in os.environ["HS_GROUP_ID"].split(",") if g.strip()]
assert groups, "no Home Sharing group id given"
name, port, mid = load_daap_identity()
for idx, raw_group in enumerate(groups):
    assert re.match(r"^[0-9a-fA-F]{8}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{12}$", raw_group), "bad Home Sharing group id: %r" % raw_group
    group = str(uuid.UUID(raw_group))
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
    path = "/etc/avahi/services/home-sharing.service" if idx == 0 else "/etc/avahi/services/home-sharing-%d.service" % (idx + 1)
    with open(path, "w") as f:
        f.write(content)
    print("Wrote %s for %s (group %s)" % (path, name, group))
PYEOF
else
    stop_wildcard
    rm -f "$HS_SERVICE" /etc/avahi/services/home-sharing-*.service
    echo "No Home Sharing group id given and HS_WILDCARD!=1; skipping _home-sharing advertisement (iPhone Music will not list this library)."
fi

avahi-daemon -r 2>/dev/null || true

# 9. Start patched mt-daapd
if command -v ngc >/dev/null 2>&1; then
    ngc -u mt-daapd || "$MTDAAPD_BIN" -d 1 -m -c "$MTDAAPD_CONF"
else
    "$MTDAAPD_BIN" -d 1 -m -c "$MTDAAPD_CONF"
fi

sleep 3
echo "=== Process check ==="
ps aux | grep -E "mt-daapd|wildcard-mdns" | grep -v grep || true
echo "=== Recent mt-daapd.log ==="
tail -n 20 /var/log/mt-daapd.log || true
if [ "$HS_WILDCARD" = "1" ] && [ -f "$WILDCARD_LOG" ]; then
    echo "=== Recent wildcard-mdns.log ==="
    tail -n 20 "$WILDCARD_LOG" || true
fi
echo "Patch applied successfully. Run revert_patch.sh to roll back at any time."
