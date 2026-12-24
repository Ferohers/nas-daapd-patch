# Agent notes — NAS mt-daapd + iPhone Music

Goal: play the NAS owner's own (unprotected) MP3 library in the **iPhone Music app**,
served by the **patched `mt-daapd` on the NAS itself**. The owner's Mac must not be
required to stay on. Do not present a Mac-dependent relay as the solution; it was only
a diagnostic/capture tool.

## Devices / addresses (home LAN, may change)
- NAS: `192.168.1.35:3689`, server name **PCloud**, 249 tracks, db id 1. Patched binary
  installed via `apply_patch.sh` (Range/206, artwork, modern meta — those work).
- Mac: `192.168.1.19` (en0), Home Sharing/Music sharing on `3689` ("Altan Duman's Library").
- iPhone: `192.168.1.16`. Software: Music/4026.210.3, Client-iTunes-Sharing-Version 3.16.
- Lab: QEMU ARMv7 guest, `192.168.1.19:3690` → guest 3689, one MP3, name "DAAP ARM Lab".
  Start: `LAB_BINARY=out/mt-daapd-lab tests/lab.sh "$(ipconfig getifaddr en0)" "../12 - ZZ Top - Beer Drinkers & Hell Raisers (2006 Remaster).mp3"`;
  stop: `tests/lab.sh stop`. Rebuild lab binary: `bash out/build/daap-build.sh`.

## iOS discovery (hard-won)
- The iPhone Music picker lists **Home Sharing services only** (`_home-sharing._tcp`
  with the owner's group subtype `_home-sharing._tcp,_<hsgid>` + matching `hG` TXT).
  Plain `_daap._tcp` entries (e.g. NAS "PCloud") never appear in the picker.
  Advertising `_daap`-only to iOS is useless — don't repeat that test.
- Working HS advertisement = `tests/bonjour.py`: group id from
  `out/lab/home-sharing-group`, lab client id `out/lab/lab-id`, TXT keys
  dmv/hQ/MID/Version/iTSh Version/DvSv/DvTy/Machine Name/OSsi/iCSV/hG/Database ID/Machine ID/hC.
- Never share the group file; it stays in gitignored `out/lab/`.

## iPhone connection sequence (observed via relay to the real Mac)
1. `GET /login` → 200 DMAP (mlid = session). Phone then builds its FPLY payload
   against **this** session.
2. `POST /fp-setup` (16-byte body, `FPLY 02 01 01 00 …`, tail bytes vary per session)
   → Mac 200, `application/octet-stream`, ~142-byte FPLY body (gzipped on the wire
   when phone sends `Accept-Encoding: gzip`).
3. `POST /fp-setup` (164 bytes, built from step 2's reply) → Mac 200, ~34-byte body.
4. `GET /home-share-verify` (with `Client-Daap-Validation` header) → 204.
5. `GET /databases`, `/databases/<id>/containers[/<id>/items]`, `/update` (long-poll),
   `/authorized-dsids-update`, `/get-authorized-account-token`, artwork, `*.mp3` (206).
   Later requests carry `Client-Daap-Validation`; mt-daapd ignores it, fine.

## Dead ends (verified, don't retry)
- Empty `200` for `/fp-setup` in the daemon: phone retries POST /fp-setup forever
  (834 attempts, 1 login, 0×`/databases`, picker greys out). Status codes alone aren't
  enough — it parses the FPLY body to build round 2.
- HTTP 501 (previous experiment) and admin 401: phone logs out immediately.
- Proxy logging the phone into the *NAS* first, then rewriting session-id to the Mac's:
  Mac answers `403` to fp-setup — the phone's FPLY payload is bound to the session it
  logged into. If a relay is ever used for capture, the phone's `/login` must reach the
  Mac verbatim; log into the NAS on the side and rewrite session-id only NAS-ward.
- Leaked Mac sessions (logins without Mac `/logout`) exhaust the Mac's limit:
  new logins get `503` body `100`. Recover by `GET /logout?session-id=<id>` on
  `127.0.0.1:3689` for each leaked id (ids are in old proxy logs) or waiting for expiry.
- **iOS Music `4026.210.3` album artwork on `Recently Added` / `Albums` (proven Apple bug, don't chase):**
  Even against the real macOS Home Sharing server (`Altan Duman's Library`), iPhone Music shows grey music
  notes on `Recently Added` and sends `GET /databases/<id>/items/0/extra_data/artwork?mw=4294967295&mh=4294967295`
  (real Mac replies `400`; our NAS replies `204`). Injecting `mper`, `mcti`, `asdk`, `aeMK`, `ased`, `asac`,
  and `aeCS` did not change it. Real album covers only load via `items/<id>/extra_data/artwork` during playback.
  Returning a solid PNG for `items/0` paints every tile that same color — keep `items/0` returning `204`.

## Relay (diagnostic only — needs Mac on)
`out/lab/fp-proxy.py` / saved copy `tests/fp-proxy.py` + `tests/phone-relay.sh`:
forwards login/fp-setup/verify/authorized/token to the Mac, everything else to NAS/lab.
Proved the sequence above and that iPhone plays the NAS library through it — but the
owner will not keep the Mac on 24h, so this is **not** the deliverable.

## Standalone — WORKS: construct SAP replies in the daemon (verified on lab + phone)
FairPlay SAP structure (from public AirPlay SAP write-ups, confirmed by probing the
Mac): header `FPLY`, major 2, minor 1, phase at byte 6 (req 1/3, resp 2/4), BE length
at 8. Round 1: 16-byte request (mode at byte 14; Mac 403s wrong type/prefix, echoes
mode at resp byte 13, rest freshly random per call). Round 2: 164-byte request;
**reply = 12-byte header (phase 4, len 20) + request bytes [144:164] echoed** — no
server secret in m4. Implementation in `ws_homesharing_bypass` (`src/webserver.c`,
`src/fp-canned.h`): round 1 = synthetic challenge (header + mode echoed + zeroes; a captured
template also worked); round 2 = echo construction; body consumed, keep-alive
(Mac does login+rounds+verify on one connection). `/authorized-dsids-update` and
`/get-authorized-account-token` are **guest** responses (empty DSID list / status
only — no embedded DSID or account token anywhere; captured secret files deleted).
All verified playing on the phone with nothing captured from the Mac embedded. Verified: phone played the lab track
end-to-end (full 8 MB streamed) with **no Mac relay**. Cross-session *replay* of
round 2 fails (phone rejects, loops empty POSTs) — construction is the fix, not replay.
NAS install: `apply_patch.sh <binary> <hsgid>` also writes
`/etc/avahi/services/home-sharing.service`; `revert_patch.sh` removes/restores it.
No wildcard group exists (verified by variant matrix: random subtype invisible
twice; real subtype + random `hG` lists **and plays**; random subtype + real
`hG` invisible; no-subtype/no-`hG` invisible — iOS browses only its own
subtype, `hG` TXT is not consulted for listing/playback). Multiple accounts:
pass a comma-separated UUID list; one service file per group is written and
each phone picks up its own. Avahi subtype format
`_<uuid>._sub._home-sharing._tcp` is correct per Avahi's own example.service.
Deep prior-art search: see `research-home-sharing.md` §6.
Reboot persistence of that file is untested. `out/mt-daapd.new` = zig-built lab binary
candidate; the GitHub Actions binary (existing workflow) is the proven-on-NAS build.
Prior-art survey (OwnTone stance, AirPlay receiver fixed-reply pattern, iOS DAAP
clients, group-UUID handling): see `research-home-sharing.md`.

## Working state / files
- Daemon source: `mt-daapd-0.2.4.2/src/{webserver.c,webserver.h,main.c}` (bypass handler,
  currently empty-200/204 stubs). `tests/check_setup.py` covers those routes;
  `tests/check_daap.py` covers library/artwork/range via plain DAAP (both pass on lab).
- `tests/README.md` has the full chronology. NAS remains on the previously installed
  patched binary; do not install experimental builds on the NAS until proven on the lab
  with the phone.
- SSH to NAS is password-only. Do not ask the owner to paste passwords into chat.
  `sudo` on the Mac worked via admin prompt in earlier captures; the password they
  once pasted must not be stored or repeated.
