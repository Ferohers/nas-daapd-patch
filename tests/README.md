# Testing the NAS binary on a Mac

## What works

The patched `mt-daapd` serves DAAP libraries, embedded artwork and seekable audio. On this network the NAS identified itself as **PCloud** with 249 tracks. The old **HomeShare Lab** VM reported three. **DAAP ARM Lab** is a separate one-track guest. The launcher defaults to `out/mt-daapd` and accepts a separate build via `LAB_BINARY`. Each has its own database and item IDs.

The sample MP3 downloaded from both PCloud and the ARM guest matched the local file byte for byte. A muted macOS AVPlayer started each stream and advanced past 31 seconds after seeking to 30 seconds. The player test opens the track URL directly. It doesn't exercise the Music library interface.

## Start and stop the lab

Run from the repository root on a Mac with QEMU, Python 3 and the usual macOS command line tools. Choose a trusted LAN and a test MP3 longer than 32 seconds. Any device that can reach the chosen address and port can read that track.

```sh
tests/lab.sh "$(ipconfig getifaddr en0)" ../*.mp3
```

Supply the active private IPv4 address explicitly if Wi-Fi uses another interface. Pass a single filename if there are multiple MP3s. The script downloads and checks the Alpine ARMv7 kernel and initial RAM disk on first launch. If Alpine rotates the files and a checksum fails, verify the new release before updating the pinned hashes.

QEMU boots the static ARM executable with a copy of the track in RAM. There are no host file shares or persistent guest disks. The guest runs the server as nobody, with a randomly generated admin password. QEMU forwards port 3690 on the specified LAN address to port 3689 in the guest. Bonjour publishes `DAAP ARM Lab` over `_daap._tcp`. The terminal prints a direct track URL. The Mac must stay awake for the lab.

```sh
dns-sd -L "DAAP ARM Lab" _daap._tcp local.
# Stop the lookup with Ctrl-C. The server keeps running.
tail -f out/lab/console.log
# Stop following the log with Ctrl-C. To shut down the guest and withdraw Bonjour, run
tests/lab.sh stop
```

## Test discovery in the iPhone or iPad Music app

The optional discovery test uses the Home Sharing group of the test devices. The lab reads that UUID from `out/lab/home-sharing-group` on startup. This file and the generated lab ID stay outside version control. The registration is confined to that group. As with the original discovery test, Bonjour broadcasts the configured group ID on the LAN. Use a trusted network.

When configured, the launcher registers a second service under `_home-sharing._tcp` with the group subtype and matching `hG`. The lab keeps its own name and identifiers. The startup check browses the subtype, resolves the target and compares its TXT fields. The regular DAAP service remains available. Stop the lab and move the group file aside to return to DAAP-only testing.

After the startup checks complete, open the Library menu in Music and select **DAAP ARM Lab**. Watch `out/lab/console.log` for a new login from the device. The startup smoke test has already logged in from the Mac and logged out. The ARM daemon logs request paths with query strings removed. Its responses go directly to the client. Discovery, login, a database listing, and a stream are separate milestones. Only the guest contains just the single sample track.

## Verify a running server

The Python check logs in, requests the first item, checks artwork and two byte ranges, and logs out. It assumes one database, an unpassworded library and a track at least 8192 bytes long. A 204 artwork response means no embedded or folder image was available.

```sh
python3 tests/check_daap.py daap-arm-lab.local --port 3690
python3 tests/check_daap.py 192.168.1.35
```

Use a current track URL printed by the check. A rescan or a different server can change the ID. Open that URL on the iPhone or iPad on the same Wi-Fi network and seek forward. The log should show the sample stream. To automate a muted playback check on macOS, use the following commands with the printed URL.

```sh
swiftc -parse-as-library tests/Playback.swift -o out/playback
out/playback 'http://daap-arm-lab.local:3690/databases/1/items/396.mp3'
```

## Test the Home Sharing bypass response

The original binary remains in `out/mt-daapd`. This lab used a separate static ARMv7 build in `out/mt-daapd-lab` compiled with Zig 0.13.0 targeting musl. The launcher checks the executable digest in the guest against the selected file. To restart the lab with this build and run the HTTP regression tests, use the following commands.

```sh
tests/lab.sh stop
LAB_BINARY=out/mt-daapd-lab tests/lab.sh "$(ipconfig getifaddr en0)" ../*.mp3
python3 tests/check_setup.py
```

The bypass routes answer the Home Sharing calls iOS Music makes before `/databases` — `POST /fp-setup`, `GET /home-share-verify`, `GET /authorized-dsids-update` and `GET /get-authorized-account-token` — with an empty success response (204 for verify, 200 otherwise). This supersedes the earlier experiment that returned HTTP 501, which made the phone log out before requesting any database. The routes skip form decoding, omit the admin challenge and HTML, disable caching and close the connection because the request body was left unread. The test also checks that the admin root still requires authentication and the DAAP service still answers.

This does not implement a FairPlay exchange. It assumes the library holds only the owner's unprotected files, which need no session keys to play. Standard DAAP checks, artwork, full MP3 comparison and muted AVPlayer playback with seeking passed on the previous build; the NAS was unchanged.

**Phone result: the empty success is rejected.** With the bypass build the iPhone logged in once and retried `POST /fp-setup` 834 times, never requesting `/databases` (the picker greys out both shared libraries while a connection attempt is stuck). Capturing the phone↔Mac exchange through a transparent relay showed why: the Mac answers the first 16-byte `FPLY` POST with a further FPLY body, the phone builds its 164-byte second POST from that reply, then sends `/home-share-verify` and only then `/databases`. An empty body leaves round two nothing to build on.

What works is a Mac-oracle relay ([`fp-proxy.py`](fp-proxy.py), run by [`phone-relay.sh`](phone-relay.sh)): the phone's `/login`, both `/fp-setup` rounds, `/home-share-verify`, `/authorized-dsids-update` and `/get-authorized-account-token` are forwarded verbatim to the Mac's own Home Sharing, and everything else (`/databases`, containers, items, artwork, audio, `/update`) goes to the NAS/lab with the session-id rewritten. The phone builds its FPLY payload against the session it logged into, so its login must reach the Mac — logging into the NAS first and rewriting the session afterwards makes the Mac answer 403. The proxy logs the Mac out on phone logout/login; leaked Mac sessions make the Mac refuse new logins with 503. With the relay the iPhone played the one-track lab library, and `tests/check_daap.py` against the relay port lists the NAS **PCloud** library (249 tracks). The Mac must stay on and reachable on port 3689 for the phone to connect.

**Standalone result (no Mac at runtime):** replaying captured round-2 replies fails — the phone accepts a replayed round 1 (and builds round 2 from it) but rejects a replayed round 2 and retries with empty POSTs. The SAP construction itself is the fix: round 1 is a synthetic challenge with the request's mode byte (offset 14) echoed at offset 13, and the round-2 reply is the fixed 12-byte header plus the request's own bytes 144–163 echoed, exactly as documented for AirPlay SAP receivers and confirmed against the Mac's behaviour. With the body consumed and the connection kept alive (login, both rounds and verify on one connection), the iPhone completed the exchange against the lab daemon alone, listed the track, and streamed it in full. `/authorized-dsids-update` and `/get-authorized-account-token` are guest responses (empty DSID list / status only): no DSID or account token is embedded anywhere, and the captured secret files were deleted. `apply_patch.sh` now also writes the `_home-sharing` Avahi service on the NAS (pass the Home Sharing group id as its second argument); reboot persistence of that file is untested.

## Original ARM binary

The iPhone listed **DAAP ARM Lab** in Music. The selection reached the original `out/mt-daapd` binary. After the Mac startup check logged out of session 1, the phone opened session 2. The daemon recorded two `POST /fp-setup` requests, each followed by HTTP 401. The phone never requested `/databases`. This reproduces the failure without the old relay. The iPad remains untested.

The original server parsed POST data as form variables in `src/webserver.c` before dispatching a request. In this run it logged a form parsing warning for the binary body. The missing route then sent the request to the catch-all admin handler in `src/main.c`. That fallback explains the HTTP challenge. Correcting the response code alone has not produced a working Music session.

## iPhone comparison with the Mac library

The [Home Sharing test record](home-sharing-observations.md) documents the two setup observations, the test steps and the limits of the saved trace.

The Mac session started at 01:43:27 local time. The iPhone connected to the Mac's Home Sharing service over IPv6 on port 3689. The ARM lab on port 3690 used the same phone in separate sessions. The Mac column uses observed HTTP request and status lines. The lab column uses the daemon log, where a new session confirms login. The lab login handler also returned HTTP 200 during the DAAP check.

| Event | Mac library | ARM lab |
| --- | --- | --- |
| Login | 200 | Session created |
| First setup POST | 200 | 501 |
| Next request | Second setup POST, 200 | Logout, 204 |
| Home Sharing verification | 204 | Never reached |
| Database and container listings | 200 | Never reached |
| Track stream | Two 206 responses | Never reached in Music |

The Mac's first database request came about 77 ms after login. Four later 400 responses occurred during browsing and playback. Requests overlapped on multiple connections and some long paths were truncated, so the trace cannot tie every later status to a particular request. The two MP3 requests and partial-content responses show that playback proceeded.

The original lab build issued two admin challenges instead. Neither lab build reached verification. HTTP metadata identifies the first difference but cannot establish the contents of a successful setup response. No response bodies, authorization headers or query strings are included in the comparison.

## Earlier relay results

The earlier iPhone relay targeted the three-track VM. The Home Sharing advertisement made a name visible, but the log shows no library listing from that phone. Music received HTTP 200 for login and then sent a setup request to `/fp-setup`. That build lacked a handler for the endpoint. Its catch-all admin route produced the 401 challenge. Changing the admin password would leave setup unimplemented.

In the saved experiment there were 10 logins, 3,957 logged setup requests, seven logouts and zero database requests. One empty HTTP 200 response mode accounted for 1,449 logged setup requests. The relay sampled TCP reads, so counts describe log entries and cannot establish the contents of individual HTTP bodies. No tested status produced a library listing. Avoid rerunning the rotating relay.

The phone had not yet asked for a track or its metadata. This failure tells us about Home Sharing setup, not the protection status of an MP3. The optional Home Sharing advertisement tests discovery only. It adds no authentication implementation to the server. Apple's [Home Sharing setup](https://support.apple.com/en-us/108958) describes a Mac or PC host signed in with the same Apple Account as the mobile devices. No native iPhone or iPad Music success has been verified here.
