#!/usr/bin/env python
# -*- coding: utf-8 -*-
"""Wildcard DNS-SD responder for iOS Home Sharing discovery.

Answers any _<anything>._sub._home-sharing._tcp.local PTR query (and primary
_home-sharing._tcp.local PTR) with a bundled PTR/SRV/TXT/A reply pointing at
one service instance, plus direct SRV/TXT/A/ANY queries for that instance and
host. All other names are left to Avahi / the system mDNS responder.

Compatible with both Python 2.7 (Seagate NAS OS 4.3.19.7) and Python 3.x.
Logs query names/types and reply actions only -- never raw payloads.

Usage:
    wildcard-mdns.py [group-uuid-for-TXT] [daemon-port] [nas-lan-ip]
    wildcard-mdns.py --config /etc/wildcard-mdns.conf

Config file / environment keys:
    FP_INSTANCE   Service instance / Machine Name (default: DAAP ARM Lab)
    FP_HOSTNAME   SRV target hostname (default: daap-arm-lab.local)
    FP_MID        Machine ID hex string (default: DAA00000AABB)
    FP_DBID       Database ID (default: DAA00000AABB3690, or FP_MID if set)
    FP_CLIENT_ID  Home Sharing client id hC (default: wild-card-client-id)
    FP_GROUP      UUID for ignored TXT hG= (default: zero UUID)
    FP_PORT       DAAP daemon port (default: 3690)
    FP_IP         LAN IPv4 address (default: 192.168.1.19)
    FP_RATE_LIMIT Max replies per source IP per second (default: 40; 0 disables)
    FP_VERBOSE    Set to 1 to log unhandled _home-sharing/other queries
    FP_CONFIG     Path to KEY=VALUE config file
"""
import os
import signal
import socket
import struct
import sys
import time

MDNS_ADDR = "224.0.0.251"
MDNS_PORT = 5353
DNS_TTL = 120
ZERO_UUID = "00000000-0000-0000-0000-000000000000"

PY3 = sys.version_info[0] >= 3
if PY3:
    _TEXT_TYPE = str
else:
    _TEXT_TYPE = unicode  # noqa: F821


def to_bytes(val):
    if isinstance(val, bytes):
        return val
    if isinstance(val, _TEXT_TYPE):
        return val.encode("utf-8")
    return str(val).encode("utf-8")


def byte_at(buf, idx):
    b = buf[idx]
    return b if isinstance(b, int) else ord(b)


def log(*args):
    sys.stdout.write(" ".join(str(a) for a in args) + "\n")
    sys.stdout.flush()


def labels(name_parts):
    out = []
    for part in name_parts:
        pb = to_bytes(part)
        if len(pb) > 63:
            pb = pb[:63]
        out.append(struct.pack("B", len(pb)) + pb)
    out.append(b"\x00")
    return b"".join(out)


def encode_txt(entries):
    out = []
    for entry in entries:
        eb = to_bytes(entry)
        if len(eb) > 255:
            eb = eb[:255]
        out.append(struct.pack("B", len(eb)) + eb)
    return b"".join(out)


def load_config_file(path):
    cfg = {}
    if not path or not os.path.isfile(path):
        return cfg
    f = open(path, "r")
    try:
        for raw in f:
            line = raw.strip()
            if not line or line.startswith("#") or "=" not in line:
                continue
            key, val = line.split("=", 1)
            key = key.strip()
            val = val.strip()
            if len(val) >= 2 and val[0] == val[-1] and val[0] in ("'", '"'):
                val = val[1:-1]
            if key:
                cfg[key] = val
    finally:
        f.close()
    return cfg


def build_state(argv=None, env=None):
    argv = list(sys.argv[1:] if argv is None else argv)
    env = os.environ if env is None else env

    cfg_path = env.get("FP_CONFIG", "")
    positional = []
    i = 0
    while i < len(argv):
        if argv[i] == "--config" and i + 1 < len(argv):
            cfg_path = argv[i + 1]
            i += 2
        elif argv[i].startswith("--config="):
            cfg_path = argv[i].split("=", 1)[1]
            i += 1
        else:
            positional.append(argv[i])
            i += 1

    file_cfg = load_config_file(cfg_path)

    def pick(key, default):
        if key in env and env[key] != "":
            return env[key]
        if key in file_cfg and file_cfg[key] != "":
            return file_cfg[key]
        return default

    instance_name = pick("FP_INSTANCE", "DAAP ARM Lab")
    hostname_str = pick("FP_HOSTNAME", "daap-arm-lab.local").strip(".")
    group = positional[0] if len(positional) >= 1 else pick("FP_GROUP", ZERO_UUID)
    port_str = positional[1] if len(positional) >= 2 else pick("FP_PORT", "3690")
    ip_raw = positional[2] if len(positional) >= 3 else pick("FP_IP", "192.168.1.19")
    ip = ip_raw.split("/", 1)[0].strip()

    port = int(port_str)
    if port < 1 or port > 65535:
        raise ValueError("Invalid port: %d" % port)
    ip_bytes = socket.inet_aton(ip)

    has_mid = ("FP_MID" in env and env["FP_MID"] != "") or ("FP_MID" in file_cfg and file_cfg["FP_MID"] != "")
    mid = pick("FP_MID", "DAA00000AABB")
    dbid_default = mid if has_mid else "DAA00000AABB3690"
    dbid = pick("FP_DBID", dbid_default)
    client_id = pick("FP_CLIENT_ID", "wild-card-client-id")
    rate_limit = int(pick("FP_RATE_LIMIT", "40"))
    verbose = pick("FP_VERBOSE", "0") in ("1", "true", "yes")

    instance_parts = [to_bytes(instance_name), b"_home-sharing", b"_tcp", b"local"]
    instance_low = [p.lower() for p in instance_parts]
    hostname_parts = [to_bytes(h) for h in hostname_str.split(".") if h]
    if not hostname_parts:
        raise ValueError("Invalid hostname: %r" % (hostname_str,))
    hostname_low = [p.lower() for p in hostname_parts]

    mid_txt = mid if mid.lower().startswith("0x") else ("0x%s%s" % (mid, port))
    txt_entries = [
        b"txtvers=1",
        b"dmv=131085",
        b"hQ=100",
        to_bytes("MID=%s" % mid_txt),
        b"Version=196621",
        b"iTSh Version=196624",
        b"DvSv=3442",
        b"DvTy=iTunes",
        to_bytes("Machine Name=%s" % instance_name),
        b"OSsi=0x186B3",
        b"iCSV=65540",
        to_bytes("hG=%s" % group),
        to_bytes("Database ID=%s" % dbid),
        to_bytes("Machine ID=%s" % mid),
        to_bytes("hC=%s" % client_id),
    ]

    return {
        "instance_name": instance_name,
        "instance": instance_parts,
        "instance_low": instance_low,
        "hostname_str": hostname_str,
        "hostname": hostname_parts,
        "hostname_low": hostname_low,
        "group": group,
        "port": port,
        "ip": ip,
        "ip_bytes": ip_bytes,
        "txt_rdata": encode_txt(txt_entries),
        "srv_rdata": struct.pack(">HHH", 0, 0, port) + labels(hostname_parts),
        "rate_limit": rate_limit,
        "verbose": verbose,
    }


def _read_dns_name(data, offset):
    """Parse a DNS wire name (supporting compression pointers).

    Returns (parts_list, next_offset) where next_offset is the offset right
    after the name inside the question section, or (None, None) if malformed.
    """
    length = len(data)
    parts = []
    pos = offset
    next_offset = None
    jumps = 0
    while True:
        if pos >= length:
            return None, None
        n = byte_at(data, pos)
        if n == 0:
            if next_offset is None:
                next_offset = pos + 1
            return parts, next_offset
        if (n & 0xC0) == 0xC0:
            if pos + 1 >= length:
                return None, None
            ptr = ((n & 0x3F) << 8) | byte_at(data, pos + 1)
            if ptr >= length or jumps >= 16:
                return None, None
            if next_offset is None:
                next_offset = pos + 2
            pos = ptr
            jumps += 1
        elif (n & 0xC0) != 0:
            return None, None
        else:
            pos += 1
            if pos + n > length:
                return None, None
            parts.append(data[pos:pos + n])
            pos += n
            if len(parts) > 128:
                return None, None


def parse_questions(data):
    """Parse DNS question section safely.

    Returns (questions, qcount, qend) where each question is
    (parts, qtype, qclass_no_qu, qu_requested), or (None, 0, 12) if malformed.
    """
    if len(data) < 12:
        return None, 0, 12
    qd = struct.unpack(">H", data[4:6])[0]
    off = 12
    qs = []
    for _ in range(qd):
        parts, after_name = _read_dns_name(data, off)
        if parts is None or after_name + 4 > len(data):
            return None, 0, 12
        qtype, raw_class = struct.unpack(">HH", data[after_name:after_name + 4])
        off = after_name + 4
        qu = bool(raw_class & 0x8000)
        qclass = raw_class & 0x7FFF
        qs.append((parts, qtype, qclass, qu))
    return qs, qd, off


def rr(name_parts, rtype, rdata, ttl=DNS_TTL, cache_flush=True):
    # RFC 6762 section 10.2: shared records (PTR) must NOT set cache-flush;
    # unique records (SRV, TXT, A, AAAA) set 0x8001.
    rclass = 0x8001 if cache_flush else 0x0001
    return (labels(name_parts)
            + struct.pack(">HHI", rtype, rclass, ttl)
            + struct.pack(">H", len(rdata))
            + rdata)


def _fmt_name(parts):
    try:
        raw = b".".join(to_bytes(p) for p in parts)
        text = raw.decode("utf-8", "replace")
        if PY3:
            return text
        return text.encode("utf-8", "replace")
    except Exception:
        return repr(parts)


class RateLimiter(object):
    def __init__(self, max_per_sec):
        self.max_per_sec = max_per_sec
        self.buckets = {}

    def allow(self, src_ip, now=None):
        if self.max_per_sec <= 0:
            return True
        if now is None:
            now = int(time.time())
        if len(self.buckets) > 256:
            stale = [k for k, v in self.buckets.items() if v[0] != now]
            for k in stale:
                del self.buckets[k]
        rec = self.buckets.get(src_ip)
        if rec is None or rec[0] != now:
            self.buckets[src_ip] = (now, 1)
            return True
        if rec[1] >= self.max_per_sec:
            return False
        self.buckets[src_ip] = (now, rec[1] + 1)
        return True


def handle(data, addr, state=None, log_fn=None):
    if state is None:
        state = _DEFAULT_STATE
    if log_fn is None:
        log_fn = log
    if len(data) < 12:
        return None, None

    tid = data[0:2]
    flags = struct.unpack(">H", data[2:4])[0]
    # Ignore responses (QR=1) and non-standard opcodes.
    if (flags & 0x8000) or (flags & 0x7800):
        return None, None

    qs, qd, qend = parse_questions(data)
    if not qs:
        return None, None

    instance = state["instance"]
    instance_low = state["instance_low"]
    hostname = state["hostname"]
    hostname_low = state["hostname_low"]
    srv_rdata = state["srv_rdata"]
    txt_rdata = state["txt_rdata"]
    ip_bytes = state["ip_bytes"]
    verbose = state.get("verbose", False)

    answers = []
    any_qu = False
    for parts, qtype, qclass, qu in qs:
        if qclass not in (1, 255):  # IN or ANY
            continue
        low = [p.lower() for p in parts]
        is_subtype_query = (
            len(parts) == 5
            and low[0].startswith(b"_")
            and low[1] == b"_sub"
            and low[2] == b"_home-sharing"
            and low[3] == b"_tcp"
            and low[4] == b"local"
        )
        is_primary_query = (low == [b"_home-sharing", b"_tcp", b"local"])
        if (is_subtype_query or is_primary_query) and qtype in (12, 255):
            # PTR (no cache-flush) + bundled SRV/TXT/A (Avahi-style)
            answers.append(rr(parts, 12, labels(instance), cache_flush=False))
            answers.append(rr(instance, 33, srv_rdata, cache_flush=True))
            answers.append(rr(instance, 16, txt_rdata, cache_flush=True))
            answers.append(rr(hostname, 1, ip_bytes, cache_flush=True))
            if qu:
                any_qu = True
            log_fn("PTR wildcard for %s" % _fmt_name(parts))
        elif low == instance_low and qtype in (33, 16, 255):
            if qtype in (33, 255):
                answers.append(rr(instance, 33, srv_rdata, cache_flush=True))
                log_fn("SRV for instance")
            if qtype in (16, 255):
                answers.append(rr(instance, 16, txt_rdata, cache_flush=True))
                log_fn("TXT for instance")
            if qu:
                any_qu = True
        elif low == hostname_low and qtype in (1, 255):
            answers.append(rr(hostname, 1, ip_bytes, cache_flush=True))
            if qu:
                any_qu = True
            log_fn("A for host")
        elif verbose or (len(low) >= 3 and b"_home-sharing" in low):
            if qtype in (12, 16, 33, 1, 255):
                log_fn("unhandled query %s type %d from %s" % (_fmt_name(parts), qtype, addr))

    if not answers:
        return None, None

    # Declare qd equal to the echoed question count (Apple's strict parser
    # discards packets with qd=0 when question bytes are present).
    resp = tid + struct.pack(">HHHHH", 0x8400, qd, len(answers), 0, 0)
    resp += data[12:qend]
    resp += b"".join(answers)
    if addr is None:
        dst = (MDNS_ADDR, MDNS_PORT)
    elif addr[1] != MDNS_PORT or any_qu:
        dst = addr
    else:
        dst = (MDNS_ADDR, MDNS_PORT)
    return resp, dst


def _try_join_multicast(s, bind_ip, log_fn=log, quiet=False):
    try:
        s.setsockopt(socket.IPPROTO_IP, socket.IP_MULTICAST_IF, socket.inet_aton(bind_ip))
    except (socket.error, OSError):
        pass

    for iface_ip in (bind_ip, "0.0.0.0"):
        try:
            mreq = socket.inet_aton(MDNS_ADDR) + socket.inet_aton(iface_ip)
            s.setsockopt(socket.IPPROTO_IP, socket.IP_ADD_MEMBERSHIP, mreq)
            log_fn("joined multicast %s on %s" % (MDNS_ADDR, iface_ip))
            return True
        except (socket.error, OSError) as e:
            if not quiet:
                log_fn("multicast join on %s failed: %s" % (iface_ip, e))
    return False


def _create_socket(bind_ip):
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM, socket.IPPROTO_UDP)
    s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    # On Linux, SO_REUSEADDR alone delivers multicast copies to both Avahi and
    # this responder; SO_REUSEPORT is only needed on macOS/BSD.
    if sys.platform == "darwin":
        try:
            s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEPORT, 1)
        except (AttributeError, OSError):
            pass
    s.bind(("", MDNS_PORT))

    # RFC 6762 section 11: mDNS packets use TTL=255.
    try:
        s.setsockopt(socket.IPPROTO_IP, socket.IP_MULTICAST_TTL, 255)
    except (socket.error, OSError):
        pass

    joined = _try_join_multicast(s, bind_ip)
    if not joined:
        log("multicast join deferred; will retry until interface is ready")
    return s, joined


# Backwards-compatible module globals for direct inspection/import.
_DEFAULT_STATE = None


def main():
    global _DEFAULT_STATE
    state = build_state()
    _DEFAULT_STATE = state
    limiter = RateLimiter(state["rate_limit"])

    running = [True]

    def _stop(_signum, _frame):
        running[0] = False

    signal.signal(signal.SIGTERM, _stop)
    signal.signal(signal.SIGINT, _stop)

    s, joined = _create_socket(state["ip"])
    s.settimeout(1.0)
    last_join_attempt = time.time()
    log("wildcard responder listening on %d, instance=%s host=%s -> %s:%d (rate=%d/s)" % (
        MDNS_PORT, state["instance_name"], state["hostname_str"],
        state["ip"], state["port"], state["rate_limit"],
    ))
    try:
        while running[0]:
            if not joined:
                now = time.time()
                if now - last_join_attempt >= 2.0:
                    last_join_attempt = now
                    joined = _try_join_multicast(s, state["ip"], quiet=True)
            try:
                data, addr = s.recvfrom(65536)
            except socket.timeout:
                continue
            except (socket.error, OSError) as e:
                if not running[0]:
                    break
                log("recv error: %s" % e)
                continue
            try:
                resp, dst = handle(data, addr, state=state)
                if resp:
                    if addr and not limiter.allow(addr[0]):
                        continue
                    s.sendto(resp, dst)
            except Exception as e:
                log("packet handling error: %s" % e)
    finally:
        s.close()
        log("wildcard responder stopped")


if __name__ == "__main__":
    main()
