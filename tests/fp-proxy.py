#!/usr/bin/env python
"""HTTP-aware Home Sharing relay for the owner's own devices.

Python 2.7/3 compatible (runs on the Mac and on the NAS). Phone <-> proxy
(3691) <-> Mac Home Sharing (3689, FP_MAC_HOST) for the FairPlay setup
calls a stock Mac completes; phone <-> proxy <-> NAS DAAP for the actual
library. Defaults to the NAS at 192.168.1.35:3689; override with
FP_NAS_HOST/FP_NAS_PORT (lab: 192.168.1.19/3690; on the NAS itself:
127.0.0.1/3689). The phone's /login goes
to the Mac verbatim (it builds its FPLY payload against that session); the
proxy logs into the NAS on the side and rewrites session-id only on
NAS-bound requests. Mac sessions are logged out on phone logout/login --
leaked sessions make the Mac refuse new logins (503/100).
Logs only method/path/status/lengths -- never bodies or credential headers.
Run via tests/phone-relay.sh, which also registers the Bonjour service.
"""
import gzip, os, re, socket, threading

LISTEN = ("0.0.0.0", int(os.environ.get("FP_LISTEN_PORT", "3691")))
MAC = ("127.0.0.1", int(os.environ.get("FP_MAC_PORT", "3689")))
NAS = (os.environ.get("FP_NAS_HOST", "192.168.1.35"),
       int(os.environ.get("FP_NAS_PORT", "3689")))
MAC_PATHS = {"/fp-setup", "/home-share-verify",
             "/authorized-dsids-update", "/get-authorized-account-token"}

mac_lock = threading.Lock()
mac_conn = None      # (sock, buffered reader)
mac_session = None
nas_session = None


def log(*args):
    print(*args, flush=True)


class Conn:
    """One buffered HTTP connection with exact-length reads."""
    def __init__(self, sock):
        self.sock = sock
        self.buf = bytearray()

    def _fill(self):
        data = self.sock.recv(65536)
        if not data:
            raise EOFError
        self.buf += data

    def read_until(self, sep):
        while True:
            i = self.buf.find(sep)
            if i >= 0:
                out = bytes(self.buf[:i + len(sep)])
                del self.buf[:i + len(sep)]
                return out
            self._fill()

    def read_exact(self, n):
        while len(self.buf) < n:
            self._fill()
        out = bytes(self.buf[:n])
        del self.buf[:n]
        return out

    def read_request(self):
        head = self.read_until(b"\r\n\r\n")
        lines = head.decode("latin1").split("\r\n")
        headers = []
        for line in lines[1:]:
            if ":" in line:
                k, v = line.split(":", 1)
                headers.append((k.strip(), v.strip()))
        clen = int(dict((k.lower(), v) for k, v in headers).get("content-length", "0") or 0)
        body = self.read_exact(clen) if clen else b""
        return lines[0], headers, body

    def read_response_head(self):
        head = self.read_until(b"\r\n\r\n")
        lines = head.decode("latin1").split("\r\n")
        headers = []
        for line in lines[1:]:
            if ":" in line:
                k, v = line.split(":", 1)
                headers.append((k.strip(), v.strip()))
        return lines[0], headers, head

    def send(self, start_line, headers, body=b"", head_only=False):
        out = start_line + "\r\n"
        for k, v in headers:
            out += f"{k}: {v}\r\n"
        out += "\r\n"
        self.sock.sendall(out.encode("latin1"))
        if body and not head_only:
            self.sock.sendall(body)


def header_map(headers):
    return {k.lower(): v for k, v in headers}


def rewrite_session(path, to_session):
    if to_session is None:
        return path
    return re.sub(r"session-id=\d+", f"session-id={to_session}", path)


def parse_mlid(body):
    i = body.find(b"mlid")
    if i >= 0 and i + 12 <= len(body):
        return int.from_bytes(body[i+8:i+12], "big")
    return None


def maybe_decompress(body, headers):
    if body and "gzip" in header_map(headers).get("content-encoding", ""):
        try:
            return gzip.decompress(body)
        except OSError:
            return body
    return body


def mac_logout():
    """End the Mac session cleanly; leaked sessions exhaust the Mac's limit (503/100)."""
    global mac_conn, mac_session
    if mac_conn is None or mac_session is None:
        return
    try:
        mac_conn.sock.sendall((
            f"GET /logout?session-id={mac_session} HTTP/1.1\r\nHost: 127.0.0.1:3689\r\n"
            "Client-DAAP-Version: 3.9\r\nConnection: keep-alive\r\n\r\n").encode())
        line, headers, _head = mac_conn.read_response_head()
        clen = int(header_map(headers).get("content-length", "0") or 0)
        if clen:
            mac_conn.read_exact(clen)
        log(f"mac logout {line}")
    except (EOFError, OSError) as e:
        log(f"mac logout failed: {e}")
    try:
        mac_conn.sock.close()
    except OSError:
        pass
    mac_conn = None; mac_session = None


def nas_login_new():
    """Proxy-side NAS login on a throwaway connection; return its session id."""
    sock = socket.create_connection(NAS, timeout=10)
    conn = Conn(sock)
    conn.sock.sendall(
        b"GET /login HTTP/1.1\r\nHost: 127.0.0.1:3690\r\nClient-DAAP-Version: 3.9\r\n"
        b"Accept-Encoding: identity\r\nConnection: close\r\n\r\n")
    _line, headers, _head = conn.read_response_head()
    clen = int(header_map(headers).get("content-length", "0") or 0)
    body = conn.read_exact(clen) if clen else b""
    sock.close()
    sid = parse_mlid(body)
    log(f"nas login session={sid}")
    return sid


def forward(to_conn, start_line, headers, body, expect_body=True):
    to_conn.send(start_line, headers, body)
    line, rheaders, head = to_conn.read_response_head()
    hmap = header_map(rheaders)
    status = line.split(" ")[1] if " " in line else "?"
    if not expect_body or status in ("204", "304"):
        return line, rheaders, b""
    clen = hmap.get("content-length")
    if clen is not None:
        return line, rheaders, to_conn.read_exact(int(clen)) if int(clen) else b""
    return line, rheaders, None  # close-delimited; caller streams


def stream_to_client(client, line, rheaders, from_conn, head_only=False):
    """Send head, then stream body by Content-Length (or to EOF)."""
    line_out = line + "\r\n" + "".join(f"{k}: {v}\r\n" for k, v in rheaders) + "\r\n"
    client.sock.sendall(line_out.encode("latin1"))
    if head_only:
        return
    hmap = header_map(rheaders)
    status = line.split(" ")[1] if " " in line else "?"
    if status in ("204", "304"):
        return
    clen = hmap.get("content-length")
    remaining = int(clen) if clen is not None else None
    while remaining is None or remaining > 0:
        chunk = from_conn.read_exact(min(65536, remaining) if remaining is not None else 65536) \
            if remaining is not None else None
        if remaining is None:
            if from_conn.buf:
                chunk = bytes(from_conn.buf); from_conn.buf.clear()
            else:
                data = from_conn.sock.recv(65536)
                if not data:
                    break
                chunk = data
        client.sock.sendall(chunk)
        if remaining is not None:
            remaining -= len(chunk)


def handle_client(client_sock, addr):
    global mac_conn, mac_session, nas_session
    client = Conn(client_sock)
    nas = Conn(socket.create_connection(NAS, timeout=10))
    log(f"phone connection from {addr}")
    try:
        while True:
            try:
                start_line, headers, body = client.read_request()
            except EOFError:
                break
            method, path = start_line.split(" ")[0], start_line.split(" ")[1]
            clean = path.split("?")[0]
            hmap = header_map(headers)
            head_only = method.upper() == "HEAD"
            if clean in MAC_PATHS:
                with mac_lock:
                    if mac_conn is None:
                        log(f"  {method} {clean}: no Mac connection (login not seen?)")
                        client.send("HTTP/1.1 502 Bad Gateway", [("Content-Length", "0")], head_only=head_only)
                        continue
                    # Phone session-id already is the Mac session (its /login went to the Mac).
                    mheaders = [(k, "127.0.0.1:3689" if k.lower() == "host" else v)
                                for k, v in headers]
                    mstart = f"{method} {path} HTTP/1.1"
                    log(f"  {method} {path} -> MAC body={len(body)} {body[:16].hex()}")
                    try:
                        line, rheaders, rbody = forward(mac_conn, mstart, mheaders, body, not head_only)
                    except (EOFError, OSError) as e:
                        log(f"  {method} {clean} (mac) failed: {e}")
                        client.send("HTTP/1.1 502 Bad Gateway", [("Content-Length", "0")], head_only=head_only)
                        mac_conn = None; mac_session = None
                        continue
                    log(f"  {method} {clean} <- MAC {line} body={len(rbody) if rbody is not None else 'stream'}")
                    if rbody is None:
                        mac_conn = None; mac_session = None
                        client.send(line, rheaders)
                    else:
                        client.send(line, rheaders, rbody, head_only)
            elif clean == "/login":
                # The phone's own login must reach the Mac verbatim: it builds its
                # FPLY payload against this session. Log into the NAS on the side
                # and rewrite session-id only on NAS-bound requests.
                with mac_lock:
                    mac_logout()
                    mac_conn = Conn(socket.create_connection(MAC, timeout=10))
                    mheaders = [(k, "127.0.0.1:3689" if k.lower() == "host" else v)
                                for k, v in headers]
                    line, rheaders, rbody = forward(mac_conn, start_line, mheaders, body, not head_only)
                    mac_session = parse_mlid(maybe_decompress(rbody or b"", rheaders))
                    nas_session = nas_login_new()
                    log(f"  GET /login -> MAC {line} mac_session={mac_session} nas_session={nas_session}")
                    client.send(line, rheaders, rbody or b"", head_only)
            else:
                npath = rewrite_session(path, nas_session) if nas_session else path
                nstart = f"{method} {npath} HTTP/1.1"
                line, rheaders, rbody = forward(nas, nstart, headers, body, not head_only)
                if rbody is None:
                    log(f"  {method} {clean} -> NAS {line} (streaming)")
                    stream_to_client(client, line, rheaders, nas, head_only)
                    break
                log(f"  {method} {clean} -> NAS {line} body={len(rbody)}")
                client.send(line, rheaders, rbody, head_only)
                if clean == "/logout":
                    with mac_lock:
                        mac_logout()
                    nas_session = None
                    break
    except (EOFError, OSError) as e:
        log(f"connection ended: {e}")
    finally:
        try: nas.sock.close()
        except OSError: pass
        try: client_sock.close()
        except OSError: pass


def main():
    srv = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    srv.bind(LISTEN)
    srv.listen(50)
    log(f"proxy listening on {LISTEN}; MAC={MAC} NAS={NAS}")
    while True:
        sock, addr = srv.accept()
        threading.Thread(target=handle_client, args=(sock, addr), daemon=True).start()


if __name__ == "__main__":
    main()
