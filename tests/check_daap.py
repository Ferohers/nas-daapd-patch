#!/usr/bin/env python3
"""Read-only DAAP smoke test for the NAS or a local test instance."""
import argparse
import http.client
import re
import struct
import sys


def fields(data):
    offset = 0
    while offset < len(data):
        if len(data) - offset < 8:
            raise ValueError("Truncated DMAP header")
        tag, length = struct.unpack_from(">4sI", data, offset)
        offset += 8
        if length > len(data) - offset:
            raise ValueError(f"Truncated {tag!r} value")
        yield tag, data[offset:offset + length]
        offset += length


def number(data):
    return int.from_bytes(data, "big")


def check(host, port):
    def request(path, status=200, headers=None):
        conn = http.client.HTTPConnection(host, port, timeout=10)
        try:
            conn.request("GET", path, headers={"Client-DAAP-Version": "3.9", **(headers or {})})
            response = conn.getresponse()
            expected = (status,) if isinstance(status, int) else status
            if response.status not in expected:
                raise ValueError(f"{path.split('?')[0]} returned HTTP {response.status}, expected {expected}")
            body = response.read(8 * 1024 * 1024 + 1)
            if len(body) > 8 * 1024 * 1024:
                raise ValueError("Response exceeded test limit")
            return response.status, response.headers, body
        finally:
            conn.close()

    def dmap(path, root):
        _, _, body = request(path)
        data = dict(fields(dict(fields(body))[root]))
        if number(data[b"mstt"]) != 200:
            raise ValueError(f"{root!r} returned a DMAP error")
        return data

    info = dmap("/server-info", b"msrv")
    print("Server", info[b"minm"].decode("utf-8", "replace"))
    session = number(dmap("/login", b"mlog")[b"mlid"])
    query = f"?session-id={session}"
    try:
        databases = dmap("/databases" + query, b"avdb")
        db = dict(fields(dict(fields(databases[b"mlcl"]))[b"mlit"]))
        items = f"/databases/{number(db[b'miid'])}/items"
        result = dmap(items + query + "&meta=dmap.itemid,daap.songformat&index=0-0", b"adbs")
        print("Library tracks", number(result[b"mtco"]))
        if not result[b"mlcl"]:
            raise ValueError("No tracks available to test")
        item = dict(fields(dict(fields(result[b"mlcl"]))[b"mlit"]))
        base = f"{items}/{number(item[b'miid'])}"
        fmt = item[b"asfm"].decode("ascii")
        if not re.fullmatch(r"[a-zA-Z0-9]+", fmt):
            raise ValueError("Invalid track format")
        print(f"Track URL http://{host}:{port}{base}.{fmt}")
        status, headers, art = request(base + "/extra_data/artwork" + query, (200, 204))
        if status == 200 and (not art or not headers.get_content_type().startswith("image/")):
            raise ValueError("Expected artwork")
        print("Artwork", status, headers.get_content_type() if art else "none", len(art), "bytes")
        for start, end in [(0, 1), (4096, 8191)]:
            status, headers, audio = request(base + "." + fmt + query, 206, {
                "Range": f"bytes={start}-{end}"
            })
            span = headers.get("Content-Range", "")
            if not re.fullmatch(rf"bytes {start}-{end}/[0-9]+", span) or len(audio) != end - start + 1:
                raise ValueError(f"Incorrect byte range {span!r} ({len(audio)} bytes)")
            print("Audio", status, headers.get_content_type(), span)
    finally:
        request("/logout" + query, 204)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("host")
    parser.add_argument("--port", type=int, default=3689)
    args = parser.parse_args()
    try:
        check(args.host, args.port)
    except (OSError, http.client.HTTPException, ValueError, KeyError) as error:
        sys.exit(f"DAAP check failed: {error}")
