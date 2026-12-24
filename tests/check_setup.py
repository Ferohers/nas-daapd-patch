#!/usr/bin/env python3
"""Regression test for Home Sharing replay handling on the unpassworded ARM lab."""
import argparse
from http.client import HTTPConnection


def check(host, port):
    # (method, path, body, expected status, expected response length or None)
    cases = [
        ("POST", "/fp-setup?session-id=1", b"lab\x00binary&payload", 200, 0),
        ("POST", "/fp-setup", b"", 200, 0),
        ("POST", "/fp-setup?session-id=1", b"F" * 16, 200, 142),
        ("POST", "/fp-setup?session-id=1", b"F" * 164, 200, 32),
        ("HEAD", "/fp-setup", None, 200, 0),
        ("GET", "/home-share-verify?session-id=1", None, 204, 0),
        ("GET", "/authorized-dsids-update?session-id=1", None, 200, 52),
        ("GET", "/get-authorized-account-token?session-id=1", None, 200, 32),
        ("GET", "/", None, 401, None),
        ("GET", "/server-info", None, 200, None),
    ]
    for method, path, data, expected, blen in cases:
        conn = HTTPConnection(host, port, timeout=5)
        try:
            headers = {"Content-Type": "application/x-www-form-urlencoded"} if data is not None else {}
            conn.request(method, path, body=data, headers=headers)
            response = conn.getresponse()
            print(method, path, response.status, response.reason)
            if response.status != expected:
                raise ValueError(f"Expected {expected}")
            if blen is not None:
                for name, value in (("Cache-Control", "no-store"), ("WWW-Authenticate", None)):
                    if response.getheader(name) != value:
                        raise ValueError(f"Unexpected {name} header")
                if response.getheader("Connection") not in ("close", "keep-alive"):
                    raise ValueError("Unexpected Connection header")
                body = response.read() if method != "HEAD" else b""
                if len(body) != blen:
                    raise ValueError(f"Expected {blen} body bytes, got {len(body)}")
                expected_clen = None if expected == 204 else str(blen)
                if response.getheader("Content-Length") != expected_clen:
                    raise ValueError(f"Unexpected Content-Length header: {response.getheader('Content-Length')!r} != {expected_clen!r}")
            if expected == 401 and not response.getheader("WWW-Authenticate"):
                raise ValueError("Missing admin challenge")
        finally:
            conn.close()


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("host", nargs="?", default="daap-arm-lab.local")
    parser.add_argument("--port", type=int, default=3690)
    args = parser.parse_args()
    check(args.host, args.port)
