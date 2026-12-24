#!/usr/bin/env python3
"""Unit and Python 2.7 compatibility checks for tests/wildcard-mdns.py."""
import ast
import importlib.util
import os
import pathlib
import socket
import struct
import tempfile

ROOT = pathlib.Path(__file__).resolve().parent
SCRIPT = ROOT / "wildcard-mdns.py"

spec = importlib.util.spec_from_file_location("wildcard_mdns", str(SCRIPT))
mod = importlib.util.module_from_spec(spec)
spec.loader.exec_module(mod)


def enc_name(dotname):
    parts = [p.encode("utf-8") for p in dotname.strip(".").split(".")]
    return b"".join(struct.pack("B", len(p)) + p for p in parts) + b"\x00"


def make_query(name_bytes, qtype=12, qclass=1, tid=b"\x12\x34", flags=0):
    return tid + struct.pack(">HHHHH", flags, 1, 0, 0, 0) + name_bytes + struct.pack(">HH", qtype, qclass)


def read_name(buf, off):
    parts = []
    while buf[off] != 0:
        n = buf[off]
        parts.append(buf[off + 1:off + 1 + n])
        off += 1 + n
    return parts, off + 1


def parse_response(resp):
    tid = resp[0:2]
    flags, qd, an, ns, ar = struct.unpack(">HHHHH", resp[2:12])
    off = 12
    for _ in range(qd):
        _, off = read_name(resp, off)
        off += 4
    rrs = []
    for _ in range(an):
        parts, off = read_name(resp, off)
        rtype, rclass, ttl, rdlen = struct.unpack(">HHIH", resp[off:off + 10])
        off += 10
        rdata = resp[off:off + rdlen]
        off += rdlen
        rrs.append((b".".join(parts), rtype, rclass, ttl, rdata))
    assert off == len(resp), "trailing bytes in response"
    return tid, flags, qd, rrs


def parse_txt(rdata):
    out = {}
    off = 0
    while off < len(rdata):
        n = rdata[off]
        item = rdata[off + 1:off + 1 + n].decode("utf-8")
        off += 1 + n
        if "=" in item:
            k, v = item.split("=", 1)
            out[k] = v
    return out


def check_py2_syntax():
    raw = SCRIPT.read_bytes()
    assert all(b < 128 for b in raw), "non-ASCII byte in wildcard-mdns.py (Python 2.7 PEP 263 risk)"
    src = raw.decode("ascii")
    tree = ast.parse(src, filename=str(SCRIPT))
    for node in ast.walk(tree):
        assert not isinstance(node, (ast.JoinedStr, ast.FormattedValue)), "f-string not allowed (Py2.7)"
        assert not isinstance(node, ast.AnnAssign), "type annotation syntax not allowed (Py2.7)"
        assert not isinstance(node, ast.AsyncFunctionDef), "async def not allowed (Py2.7)"
        if isinstance(node, ast.Call) and isinstance(node.func, ast.Name) and node.func.id == "print":
            for kw in node.keywords:
                assert kw.arg != "flush", "print(flush=) not allowed (Py2.7)"
        if isinstance(node, ast.FunctionDef):
            assert node.returns is None, "return annotation not allowed (Py2.7)"


def main():
    check_py2_syntax()
    logs = []

    with tempfile.NamedTemporaryFile("w", delete=False) as tf:
        tf.write(
            "\n".join([
                "# test config",
                "FP_INSTANCE=PCloud",
                "FP_HOSTNAME=PersonalCloud.local",
                "FP_MID=001122AABBCC",
                "FP_DBID=001122AABBCC",
                "FP_CLIENT_ID=test-client-uuid",
                "FP_GROUP=00000000-0000-0000-0000-000000000000",
                "FP_PORT=3689",
                "FP_IP=192.168.1.35",
                "FP_RATE_LIMIT=3",
                "",
            ])
        )
        cfg_path = tf.name

    try:
        state = mod.build_state(["--config", cfg_path], env={})
        assert state["instance_name"] == "PCloud"
        assert state["ip"] == "192.168.1.35"
        assert state["port"] == 3689
        assert state["rate_limit"] == 3

        # CLI args override config file values
        state_cli = mod.build_state(["--config", cfg_path, "aaaaaaaa-bbbb-cccc-dddd-eeeeeeeeeeee", "3691", "10.0.0.5"], env={})
        assert state_cli["group"] == "aaaaaaaa-bbbb-cccc-dddd-eeeeeeeeeeee"
        assert state_cli["port"] == 3691
        assert state_cli["ip"] == "10.0.0.5"
    finally:
        os.unlink(cfg_path)

    # 1. Subtype PTR query -> bundle of 4 (PTR without cache-flush, SRV/TXT/A with cache-flush)
    sub_name = "_99999999-8888-7777-6666-555555555555._sub._home-sharing._tcp.local"
    q = make_query(enc_name(sub_name), qtype=12, qclass=1)
    resp, dst = mod.handle(q, ("192.168.1.16", 5353), state=state, log_fn=logs.append)
    assert resp is not None and dst == ("224.0.0.251", 5353)
    tid, flags, qd, rrs = parse_response(resp)
    assert tid == b"\x12\x34" and flags == 0x8400 and qd == 1
    assert len(rrs) == 4
    assert rrs[0][1] == 12 and rrs[0][2] == 0x0001 and rrs[0][3] == 120  # PTR shared, no cache-flush
    assert rrs[1][1] == 33 and rrs[1][2] == 0x8001 and rrs[1][3] == 120  # SRV
    assert rrs[2][1] == 16 and rrs[2][2] == 0x8001 and rrs[2][3] == 120  # TXT
    assert rrs[3][1] == 1 and rrs[3][2] == 0x8001 and rrs[3][3] == 120   # A
    assert socket.inet_ntoa(rrs[3][4]) == "192.168.1.35"
    txt = parse_txt(rrs[2][4])
    assert txt["Machine Name"] == "PCloud"
    assert txt["Database ID"] == "001122AABBCC"
    assert txt["Machine ID"] == "001122AABBCC"
    assert txt["MID"] == "0x001122AABBCC3689"
    assert txt["hC"] == "test-client-uuid"
    assert txt["hG"] == "00000000-0000-0000-0000-000000000000"

    # 2. Primary PTR query with QU bit set -> unicast reply to source
    q_qu = make_query(enc_name("_home-sharing._tcp.local"), qtype=12, qclass=0x8001)
    resp, dst = mod.handle(q_qu, ("192.168.1.16", 5353), state=state, log_fn=logs.append)
    assert resp is not None and dst == ("192.168.1.16", 5353)
    assert len(parse_response(resp)[3]) == 4

    # 3. Non-5353 source port replies unicast
    resp, dst = mod.handle(q, ("192.168.1.16", 54321), state=state, log_fn=logs.append)
    assert resp is not None and dst == ("192.168.1.16", 54321)

    # 4. Mixed-case instance SRV/TXT/ANY and mixed-case hostname A/ANY
    for qtype, expected_count in ((33, 1), (16, 1), (255, 2)):
        qi = make_query(enc_name("pcloud._HOME-SHARING._TCP.local"), qtype=qtype)
        resp, _ = mod.handle(qi, ("192.168.1.16", 5353), state=state, log_fn=logs.append)
        assert resp is not None and len(parse_response(resp)[3]) == expected_count

    for qtype in (1, 255):
        qh = make_query(enc_name("personalcloud.LOCAL"), qtype=qtype)
        resp, _ = mod.handle(qh, ("192.168.1.16", 5353), state=state, log_fn=logs.append)
        assert resp is not None and len(parse_response(resp)[3]) == 1

    # 5. Compressed DNS name in question
    prefix = b"\x00\x01\x00\x00\x00\x01\x00\x00\x00\x00\x00\x00"
    # Question 1: _home-sharing._tcp.local (starts at offset 12)
    q1 = enc_name("_home-sharing._tcp.local") + struct.pack(">HH", 12, 1)
    # Question 2: _abcd._sub.<ptr to offset 12>
    q2 = b"\x05_abcd\x04_sub\xc0\x0c" + struct.pack(">HH", 12, 1)
    pkt_comp = b"\x00\x01\x00\x00\x00\x02\x00\x00\x00\x00\x00\x00" + q1 + q2
    qs, qd, qend = mod.parse_questions(pkt_comp)
    assert qd == 2 and len(qs) == 2 and qend == len(pkt_comp)
    assert b".".join(qs[1][0]) == b"_abcd._sub._home-sharing._tcp.local"

    # 6. Ignored packets: response (QR=1), non-standard opcode, non-.local, unrelated service, malformed
    assert mod.handle(make_query(enc_name(sub_name), flags=0x8400), ("192.168.1.16", 5353), state=state, log_fn=logs.append) == (None, None)
    assert mod.handle(make_query(enc_name(sub_name), flags=0x0800), ("192.168.1.16", 5353), state=state, log_fn=logs.append) == (None, None)
    assert mod.handle(make_query(enc_name("_abc._sub._home-sharing._tcp.example")), ("192.168.1.16", 5353), state=state, log_fn=logs.append) == (None, None)
    assert mod.handle(make_query(enc_name("_daap._tcp.local")), ("192.168.1.16", 5353), state=state, log_fn=logs.append) == (None, None)
    assert mod.handle(b"\x00\x01\x00", ("192.168.1.16", 5353), state=state, log_fn=logs.append) == (None, None)
    assert mod.handle(b"\x00\x01\x00\x00\x00\x01\x00\x00\x00\x00\x00\x00\x05_abcd", ("192.168.1.16", 5353), state=state, log_fn=logs.append) == (None, None)
    assert mod.handle(b"\x00\x01\x00\x00\x00\x01\x00\x00\x00\x00\x00\x00\xc0\x0c\x00\x0c\x00\x01", ("192.168.1.16", 5353), state=state, log_fn=logs.append) == (None, None)

    # 7. Rate limiter caps per-source burst per second
    rl = mod.RateLimiter(3)
    assert [rl.allow("192.168.1.16", now=100) for _ in range(5)] == [True, True, True, False, False]
    assert rl.allow("192.168.1.17", now=100) is True
    assert rl.allow("192.168.1.16", now=101) is True

    # 8. Unrelated query doesn't spam logs when verbose=0
    pre_logs = len(logs)
    mod.handle(make_query(enc_name("_airplay._tcp.local")), ("192.168.1.16", 5353), state=state, log_fn=logs.append)
    assert len(logs) == pre_logs

    # 9. Non-ASCII UTF-8 query name formats safely without UnicodeEncodeError
    fmt = mod._fmt_name([b"Altan\xe2\x80\x99s Mac", b"_home-sharing", b"_tcp", b"local"])
    assert "Altan" in str(fmt) and "_home-sharing" in str(fmt)

    # 10. Deferred multicast join helper returns False cleanly on unavailable iface
    class _FakeSock(object):
        def setsockopt(self, level, optname, value):
            if optname == socket.IP_ADD_MEMBERSHIP:
                raise OSError(19, "No such device")

    retry_logs = []
    assert mod._try_join_multicast(_FakeSock(), "192.0.2.1", log_fn=retry_logs.append, quiet=True) is False
    assert retry_logs == []

    print("ALL wildcard-mdns checks passed!")


if __name__ == "__main__":
    main()
