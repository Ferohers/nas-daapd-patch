From Apple with love.

# Howto: play the NAS library in iPhone Music (standalone, no Mac at runtime)

End result: the patched `mt-daapd` on the Seagate NAS advertises itself as a
Home Sharing library, completes the iPhone's FairPlay SAP (`/fp-setup`) exchange
by itself, and serves the library/audio. No Mac needs to stay on. The Mac was
only used during development to observe one real exchange.

Companion notes with the full chronology: `AGENTS.md`, `tests/README.md`.

## 0. What you need

- Seagate Personal Cloud (NAS OS 4.3.19.7), iPhone on the same Wi-Fi/LAN.
- A Mac for building/testing (does **not** need to stay on afterwards).
- This repo, the sample MP3 at `../*.mp3` relative to the repo root, QEMU + Python 3
  on the Mac for the lab test.
- The Home Sharing group UUID of your Apple Account. It is already saved locally at
  `out/lab/home-sharing-group` (gitignored — never commit or share it). If missing,
  get it from your Mac's Home Sharing setup/Music sharing settings and put the UUID
  in that file, one line.

## 1. Understand the failure (30 seconds)

iPhone Music does **not** list plain `_daap` services. It only lists
`_home-sharing._tcp` services in its own Home Sharing group, then before showing
any songs it demands:

```
GET  /login
POST /fp-setup   (16-byte FPLY body, phase 1)
POST /fp-setup   (164-byte FPLY body, phase 3, built from reply 1)
GET  /home-share-verify
GET  /databases …
```

Verified dead ends — do not retry:

| Attempt | Result |
| --- | --- |
| No `/fp-setup` handler (admin catch-all) | HTTP 401, phone logs out |
| HTTP 501 for `/fp-setup` | phone logs out |
| Empty `200` for `/fp-setup` | phone retries forever (834× observed, picker greys out) |
| Replaying a captured round-2 reply | phone builds round 2 from replayed round 1, then rejects replayed round 2 (bound to its fresh payload) and loops empty POSTs |
| Advertising `_daap` only | invisible in the iPhone picker |

What works is **constructing** the SAP replies (section 3).

## 2. Build the patched daemon (lab binary)

Sources: `mt-daapd-0.2.4.2/src/webserver.c`, `src/webserver.h`, `src/main.c`,
plus the generated `src/fp-canned.h` (section 3.3).

```sh
cd out/build
bash daap-build.sh        # writes ../../out/mt-daapd-lab (static ARMv7, musl)
file ../../out/mt-daapd-lab
```

## 3. The daemon patch

### 3.1 Register the bypass routes (`src/main.c`)

Next to the other DAAP handlers (no admin auth — binary bodies must never hit
the admin challenge):

```c
ws_registerhandler(server, "^/fp-setup$",ws_homesharing_bypass,NULL,0);
ws_registerhandler(server, "^/home-share-verify$",ws_homesharing_bypass,NULL,0);
ws_registerhandler(server, "^/authorized-dsids-update$",ws_homesharing_bypass,NULL,0);
ws_registerhandler(server, "^/get-authorized-account-token$",ws_homesharing_bypass,NULL,0);
```

Declare it in `src/webserver.h`: `extern void ws_homesharing_bypass(WS_CONNINFO *pwsc);`

In `ws_dispatcher` (`src/webserver.c`), skip form-decoding POST bodies for this
handler only (the body is binary, labelled form-urlencoded):

```c
if(pwsc->request_type == RT_POST && req_handler != ws_homesharing_bypass &&
   ws_getpostvars(pwsc) == -1) { … }
```

### 3.2 The handler (`src/webserver.c`)

FairPlay SAP framing: `FPLY`, major `2`, minor `1`, phase at byte 6
(requests 1/3, replies 2/4), big-endian length at byte 8.

- **Round 1** (16-byte request): reply with a synthetic 142-byte challenge
  (`fp_resp1`: correct header, mode/prefix bytes, zero body), echoing the
  request's mode byte: `resp[13] = req[14]`
  (confirmed by probing the Mac: tweaked mode bytes are echoed; wrong
  type/prefix gets 403 from a real server).
- **Round 2** (164-byte request): reply is the fixed 12-byte header
  (phase 4, length 20) + **request bytes `[144:164]` echoed** — the documented
  SAP m4 construction for receivers. No server secret is involved, which is
  why this works standalone while replay does not.
- `/home-share-verify` → `204`. `/authorized-dsids-update` /
  `/get-authorized-account-token` are **guest** responses: `aeAU` with status
  200 and an empty DSID list (`mrco=0`, 52 B), `aeTK` with status only (32 B).
  No DSID and no account token are embedded anywhere — verified playing
  unprotected files on the phone. (An earlier version replayed captured
  bodies containing the owner's DSID/token; replaced by these guest
  responses, and the captures were deleted.)
- Consume the POST body (`readtimed`) and keep the connection alive for
  `/fp-setup`: login + both rounds + verify share one connection, as with a Mac.
- Log path/status/lengths only — never bodies or credential headers.
  Close the connection for everything else (body unread).

```c
#include "fp-canned.h"

void ws_homesharing_bypass(WS_CONNINFO *pwsc) {
    int status = 200;
    const char *reason = "OK";
    const unsigned char *body = NULL;
    int body_len = 0;
    const char *ctype = "application/octet-stream";
    char *clen = ws_getarg(&pwsc->request_headers,"Content-Length");
    int req_len = clen ? atoi(clen) : 0;
    int keepalive = 0;
    unsigned char reqbuf[2048];
    int stored = 0;
    unsigned char resp1buf[sizeof(fp_resp1)];
    unsigned char resp2buf[sizeof(fp_resp2)];
    pwsc->close=1;
    if(!strcasecmp(pwsc->uri,"/home-share-verify")) {
        status = 204; reason = "No Content";
    } else if(!strcasecmp(pwsc->uri,"/fp-setup")) {
        if(req_len > 0 && req_len <= 65536) {
            char tmp[512]; int remaining = req_len; keepalive = 1;
            while(remaining > 0) {
                int want = remaining > (int)sizeof(tmp) ? (int)sizeof(tmp) : remaining;
                int got = readtimed(pwsc->fd,tmp,want,30.0);
                if(got <= 0) { keepalive = 0; break; }
                if(stored < (int)sizeof(reqbuf)) {
                    int copy = got < (int)sizeof(reqbuf) - stored
                             ? got : (int)sizeof(reqbuf) - stored;
                    memcpy(reqbuf + stored, tmp, copy); stored += copy;
                }
                remaining -= got;
            }
            if(keepalive) pwsc->close = 0;
        }
        if(req_len == 16 && stored >= 15) {
            memcpy(resp1buf, fp_resp1, sizeof(resp1buf));
            resp1buf[13] = reqbuf[14];
            body = resp1buf; body_len = sizeof(resp1buf);
        } else if(req_len > 100 && stored >= 164) {
            memcpy(resp2buf, fp_resp2, 12);
            memcpy(resp2buf + 12, reqbuf + 144, 20);
            body = resp2buf; body_len = sizeof(resp2buf);
        }
    } else if(!strcasecmp(pwsc->uri,"/authorized-dsids-update")) {
        body = fp_auth; body_len = sizeof(fp_auth);
        ctype = "application/x-dmap-tagged";
    } else if(!strcasecmp(pwsc->uri,"/get-authorized-account-token")) {
        body = fp_token; body_len = sizeof(fp_token);
        ctype = "application/x-dmap-tagged";
    }
    /* … send status/headers, then raw body via r_write(pwsc->fd, body, body_len) … */
}
```

### 3.3 Synthetic bodies (`src/fp-canned.h`)

All synthetic — nothing captured from any Mac is embedded. Format:

```c
static const unsigned char fp_resp1[] = {70,80,76,89,2,1,2,0,0,0,0,130,2,2,0,…}; /* 142 B synthetic challenge */
static const unsigned char fp_resp2[] = {70,80,76,89,2,1,4,0,0,0,0,20,0,…};     /* 32 B header source */
static const unsigned char fp_auth[]  = {97,101,65,85,…};                        /* aeAU guest, 52 B */
static const unsigned char fp_token[] = {97,101,84,75,…};                        /* aeTK guest, 32 B */
```

Round 2's array contributes only its 12-byte header; the 20-byte payload is
always constructed from the live request. `fp_auth` is
`aeAU{mstt=200, aeAR=3, mrco=0, mlcl{}}`; `fp_token` is `aeTK{mstt=200, aeTS=0}`
— build them with any DMAP encoder (tag + BE32 length + BE32 ints).

## 4. (Historical) how the exchange was observed

No capture is needed any more: the header above is fully synthetic and
verified. This section is retained only to explain how the protocol was
learned, using the diagnostic relay (`out/lab/fp-proxy.py`), which forwards
the phone to the Mac and dumps decompressed Mac response bodies to
`out/lab/capture-<path>-<n>.bin`:

```sh
tests/lab.sh stop
FP_NAS_HOST=192.168.1.35 FP_NAS_PORT=3689 python3 out/lab/fp-proxy.py &   # port 3691
# register the lab Home Sharing service at 3691 (dns-sd -P "DAAP ARM Lab"
# "_home-sharing._tcp,_<group>" … — see tests/bonjour.py for the TXT fields)
# iPhone: tap DAAP ARM Lab, wait for it to load, then stop the relay.
python3 - <<'PY'   # regenerate src/fp-canned.h from out/lab/capture-*.bin
import pathlib
base = pathlib.Path("out/lab")
items = [("fp_resp1","capture-fp-setup-1.bin"),("fp_resp2","capture-fp-setup-2.bin"),
         ("fp_auth","capture-authorized-dsids-update-1.bin"),
         ("fp_token","capture-get-authorized-account-token-1.bin")]
out = ["/* Canned Home Sharing setup responses captured from the owner's Mac. */"]
for name, fn in items:
    b = (base/fn).read_bytes()
    out.append("static const unsigned char %s[] = {%s};" % (name, ",".join(str(x) for x in b)))
pathlib.Path("mt-daapd-0.2.4.2/src/fp-canned.h").write_text("\n".join(out)+"\n")
PY
```

Relay gotchas learned the hard way: the phone's `/login` must reach the Mac
verbatim (it builds FPLY payloads against that session — NAS-first login gets
Mac `403`); always log Mac sessions out (`GET /logout?session-id=…`) or the Mac
starts refusing logins with `503`/`100`.

## 5. Test in the lab (before touching the NAS)

```sh
cd <repo root>
LAB_BINARY=out/mt-daapd-lab tests/lab.sh "$(ipconfig getifaddr en0)" ../*.mp3
python3 tests/check_setup.py 192.168.1.19 --port 3690   # synthetic/guest lengths, 401 root, server-info
python3 tests/check_daap.py  192.168.1.19 --port 3690   # library/artwork/range via DAAP
```

Then on the iPhone (same Wi-Fi): Music → Library picker → **DAAP ARM Lab** →
Songs → play the track. Success looks like this in `out/lab/console.log`
(relay processes **off**):

```
192.168.1.16 logging in as session 2
POST /fp-setup … (142 bytes) clen=16
POST /fp-setup … (32 bytes)  clen=164
GET /home-share-verify … -> 204
GET /databases … GET /databases/1/containers/1/items …
GET /authorized-dsids-update … GET /get-authorized-account-token …
Session 2: Streaming file 'sample.mp3' to 192.168.1.16 …
```

Stop the lab with `tests/lab.sh stop`.

## 6. Install on the NAS

Get a NAS binary with the patch. Two options:

- **Proven path:** commit + push, let GitHub Actions (`.github/workflows/`)
  build `out/mt-daapd`, download the artifact.
- **Immediate candidate:** `out/mt-daapd.new` (the Zig static build from
  section 2, copied there). It is proven in the QEMU lab but not yet on the
  NAS kernel; `apply_patch.sh` smoke-tests it (`-h` self-check) before
  installing anything.

```sh
# on the Mac:
scp out/mt-daapd.new apply_patch.sh revert_patch.sh altan@192.168.1.35:/tmp/
ssh -t altan@192.168.1.35 "sudo sh /tmp/apply_patch.sh /tmp/mt-daapd.new $(cat out/lab/home-sharing-group)"
```

`apply_patch.sh` backs up factory files to `/root/daapd_backup_orig/`, installs
the binary, applies the previous fixes (Avahi `Database ID`, playlist handling),
and — when a group id is passed as `$2` — writes
`/etc/avahi/services/home-sharing.service` (name/port/Machine ID taken from the
existing `daap.service`, client id `hC` persisted in the backup dir). That
advertisement is what makes the library appear in the iPhone picker.

**Wildcard mode (any Apple Account, no group UUID needed):** copy
`tests/wildcard-mdns.py` alongside the installer and pass `HS_WILDCARD=1`.
This removes per-group Avahi `home-sharing*.service` files (so listings do
not duplicate), installs `wildcard-mdns.py` to
`/usr/local/lib/daapd-wildcard/` with config `/etc/wildcard-mdns.conf`, and
starts it answering any `_*._sub._home-sharing._tcp.local` query with the
NAS instance (`HS_LAN_IP=<ip>` overrides auto-detected IPv4 if needed):

```sh
scp out/mt-daapd.new apply_patch.sh revert_patch.sh tests/wildcard-mdns.py altan@192.168.1.35:/tmp/
ssh -t altan@192.168.1.35 "sudo HS_WILDCARD=1 sh /tmp/apply_patch.sh /tmp/mt-daapd.new"
```

Reboot persistence of `wildcard-mdns.py` is untested on NAS OS 4.3.19.7; if
PCloud disappears after a reboot, restart it with the command printed by
`apply_patch.sh` (or re-run the installer). See `wildcard.md` for findings,
coexistence notes, and NAS acceptance checks.

**Per-account Avahi mode (fallback):** advertising a random UUID via Avahi is
invisible in the picker (iOS filters strictly by its own account's group).
For several phones on different Apple Accounts, omit `HS_WILDCARD=1` and pass
a comma-separated list — one advertisement is written per group
(`home-sharing.service`, `home-sharing-2.service`, …), and each phone picks
up its own:

```sh
ssh -t altan@192.168.1.35 "sudo sh /tmp/apply_patch.sh /tmp/mt-daapd.new $(cat out/lab/home-sharing-group),<spouse-group-uuid>"
```

Get each person's UUID from a Mac signed into their account with sharing on
(`dns-sd -L "<library>" _home-sharing._tcp local.` → `hG=`), once, at install time.

Verify on the NAS/Mac:

```sh
python3 tests/check_daap.py 192.168.1.35 --port 3689        # PCloud, 249 tracks
dns-sd -B _home-sharing._tcp local.                          # should list PCloud
```

Then iPhone: picker → **PCloud** → Songs → play. The Mac (and its relay) stay off.

Rollback at any time: `ssh -t altan@192.168.1.35 "sudo sh /tmp/revert_patch.sh"`
(restores factory binary/configs and removes the Home Sharing service file).

Known untested items: reboot persistence of `home-sharing.service` (if PCloud
vanishes after a NAS reboot, re-run the installer). If the phone ever greys out again, check
`/var/log/mt-daapd.log` on the NAS for `/fp-setup` loops first.

## 7. Troubleshooting

| Symptom | Cause / fix |
| --- | --- |
| Library missing from iPhone picker | No `_home-sharing` advertisement for its group, or Mac relay's stale entry shadowing it. Check `dns-sd -B _home-sharing._tcp local.`; ensure no leftover relay/bonjour registrations. |
| Picker greys out on tap | Phone stuck in `/fp-setup`. Check daemon log: `clen=16`→142 B then `clen=164`→32 B then `/home-share-verify` is the healthy path. Empty bodies = old binary installed. |
| Mac relay experiments: Mac `403` on fp-setup | Phone logged into the wrong server first (payload bound to its login session). Login must reach the Mac verbatim. |
| Mac login `503`, body `100` | Leaked Mac sessions. `curl 'http://127.0.0.1:3689/logout?session-id=<id>'` per leaked id (Mac side only). |
| macOS Music can't connect | Unrelated path (plain DAAP); check `Database ID` in `daap.service` and Range/artwork fixes from the original patch. |
| Playback worked, then fails days later | Check the daemon log for `/fp-setup` loops first; guest authorized/token responses have no expiry to re-capture. |
