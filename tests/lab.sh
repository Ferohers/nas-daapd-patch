#!/bin/bash
# Boot the unmodified static ARMv7 binary with one MP3 in a diskless QEMU guest.
set -euo pipefail
if [ "$#" -eq 2 ] && [[ "$2" != /* ]]; then
    set -- "$1" "$PWD/$2"
fi
cd "$(dirname "$0")/.."
lab="$PWD/out/lab"
umask 077
mkdir -p "$lab"

stop_process() {
    local file="$lab/$1.pid" pid
    [ -s "$file" ] || return 0
    pid=$(cat "$file")
    if [[ "$pid" =~ ^[0-9]+$ ]] && ps -p "$pid" -o command= | grep -Fq -- "$2"; then
        kill "$pid"
    fi
    rm -f "$file"
}

stop_lab() {
    stop_process home-sharing "dns-sd -P DAAP ARM Lab _home-sharing._tcp"
    stop_process bonjour "dns-sd -P DAAP ARM Lab"
    stop_process qemu "$lab/vmlinuz-lts"
}

if [ "${1:-}" = stop ]; then
    stop_lab
    exit 0
fi
if [ "$#" -ne 2 ] || [ ! -f "$2" ]; then
    echo "Usage: $0 LAN_IP filename.mp3 | stop" >&2
    exit 2
fi
ip=$1
python3 - "$ip" <<'NETWORK'
import ipaddress, sys
ip = ipaddress.IPv4Address(sys.argv[1])
private = ["10.0.0.0/8", "172.16.0.0/12", "192.168.0.0/16"]
if not any(ip in ipaddress.ip_network(n) for n in private):
    sys.exit("Use a private LAN address")
NETWORK
if [ -s "$lab/qemu.pid" ] && kill -0 "$(cat "$lab/qemu.pid")" 2>/dev/null; then
    echo "Lab already running. Stop it before changing the track." >&2
    exit 1
fi
binary=${LAB_BINARY:-out/mt-daapd}
file "$binary" | grep -q 'ELF 32-bit.*ARM.*statically linked' || { echo "Expected static ARM executable at $binary" >&2; exit 1; }
for tool in dns-sd qemu-system-arm cpio; do command -v "$tool" >/dev/null; done
netboot=https://dl-cdn.alpinelinux.org/alpine/v3.22/releases/armv7/netboot
for asset in vmlinuz-lts initramfs-lts; do
    if [ ! -s "$lab/$asset" ]; then
        curl -fsSL --retry 2 "$netboot/$asset" -o "$lab/$asset.tmp"
        mv "$lab/$asset.tmp" "$lab/$asset"
    fi
done
(cd "$lab" && shasum -a 256 -c - <<'HASHES'
d95826899ef1c3e05286efa15fdb4b4f985fa841f288533e94620d8fd7b1741a  vmlinuz-lts
563ce0cd3375e711bd83b00d6ec1160e1afca010b819e3ee72aff1cb9244be37  initramfs-lts
HASHES
)
tmp=$(mktemp -d "$lab/guest.XXXXXX")
started=false
ready=false
cleanup() {
    if $started && ! $ready; then
        stop_lab
    fi
    rm -rf "$tmp"
}
trap cleanup EXIT
mkdir -p "$tmp"/{web,music,db}
touch "$tmp/web/index.html"
cp "$binary" "$tmp/mt-daapd"
cp "$2" "$tmp/music/sample.mp3"
chmod 755 "$tmp/mt-daapd" "$tmp"/{web,music,db}
chmod 644 "$tmp/music/sample.mp3"
cat > "$tmp/lab.conf" <<EOF
web_root /web
port 3689
admin_pw $(openssl rand -hex 24)
db_dir /db
mp3_dir /music
servername DAAP ARM Lab
runas nobody
extensions .mp3
EOF
cat > "$tmp/lab-init" <<'INIT'
#!/bin/sh
set -e
export PATH=/bin:/sbin
busybox mount -t proc proc /proc
busybox date -s "@$(busybox cat /epoch)"
busybox mount -t sysfs sys /sys
busybox mount -t devtmpfs dev /dev
modprobe virtio_mmio
modprobe virtio_net
busybox ip link set lo up
busybox ip addr add 10.0.2.15/24 dev eth0
busybox ip link set eth0 up
busybox ip route add default via 10.0.2.2
busybox chmod 755 / /music /web
busybox chmod 644 /music/sample.mp3
busybox chown -R nobody /db
busybox sha256sum /mt-daapd
# Observe the actual daemon's request paths. Omit query strings and headers.
/mt-daapd -f -m -d 8 -D webserver,main,daap -c /lab.conf 2>&1 | busybox sed 's/[?].*//'
INIT
date +%s > "$tmp/epoch"
chmod 755 "$tmp/lab-init"
export COPYFILE_DISABLE=1
cp "$lab/initramfs-lts" "$tmp/boot.img"
(cd "$tmp" && find . -mindepth 1 ! -name boot.img | cpio -o -H newc | gzip -1) >> "$tmp/boot.img"
: > "$lab/console.log"
qemu-system-arm -name daap-arm-lab -M virt -cpu cortex-a15 -m 256M \
    -kernel "$lab/vmlinuz-lts" -initrd "$tmp/boot.img" \
    -append 'console=ttyAMA0 rdinit=/lab-init panic=1 quiet' \
    -netdev "user,id=lab,restrict=on,hostfwd=tcp:$ip:3690-:3689" -device virtio-net-device,netdev=lab \
    -no-reboot -display none -monitor none -serial "file:$lab/console.log" \
    -pidfile "$lab/qemu.pid" -daemonize
started=true
for attempt in {1..20}; do
    if curl --noproxy '*' -fsS --max-time 2 "http://$ip:3690/server-info" -o /dev/null 2>/dev/null; then
        digest=$(shasum -a 256 "$binary" | cut -d ' ' -f 1)
        grep -Fq "$digest  /mt-daapd" "$lab/console.log" || { echo "Guest binary mismatch" >&2; exit 1; }
        echo "Verified $binary inside the guest"
        python3 tests/check_daap.py "$ip" --port 3690
        python3 tests/bonjour.py "$ip"
        ready=true
        exit 0
    fi
    [ -s "$lab/qemu.pid" ] || break
    sleep 1
done
tail -40 "$lab/console.log" >&2
exit 1
