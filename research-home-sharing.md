# Research: how others tackle iPhone Music + DAAP/Home Sharing

Compiled 2026-12-24 from project documentation, source analyses and this repo's own
lab/phone experiments (see `AGENTS.md` and `howto.md`). Question: is there a known,
standalone (no Apple device/computer permanently involved) way to serve a DAAP
library to the stock iPhone Music app, and who else has solved parts of it?

## TL;DR

| Approach used by others | Works in stock iOS Music app? | Needs Apple host awake? | Notes |
| --- | --- | --- | --- |
| OwnTone / forked-daapd (maintained mt-daapd successor) | **No** — maintainers state Home Sharing is unsupported/uncracked | No | For iOS they point to Simple DAAP Client, web UI, MPD apps, VLC stream |
| Apple Mac/PC with Home Sharing (relay/oracle) | Yes | **Yes** | The only commercially supported server; our relay borrowed exactly this |
| Open AirPlay receivers (shairport-sync, UxPlay, …) — as *senders’ counterpart* | n/a (different protocol direction) | No | Their `/fp-setup` answering pattern (fixed replies + echo) is what our daemon now mimics |
| Third-party iOS DAAP client apps (Simple DAAP Client) | n/a (replaces Music app) | No | Explicitly works against mt-daapd-class servers via plain DAAP |
| **This repo: constructed SAP replies + guest authorized/token in mt-daapd** | **Yes (verified on lab + iPhone)** | **No** | Fixed/synthetic challenge + m4 echo; guest DMAP for authorized/token (no prior art found for these two endpoints) |

## 1. Discovery: the group UUID is a hard filter, and nobody wildcards it

- Apple’s own Home Sharing documentation requires every device to be signed in
  with the **same Apple ID**; iOS exposes this internally as a
  `homeSharingGroupID` on each discovered library
  (`HSHomeSharingLibrary` in Apple’s HomeSharing framework headers).
- Own experiments here: a NAS advertising plain `_daap` (“PCloud”) never appears
  in the picker; a lab advertising `_home-sharing` under a **random** UUID was
  likewise invisible (not listed at all). With the account’s real group UUID
  (`_<uuid>._sub._home-sharing._tcp` subtype + TXT `hG=<uuid>`) it appears and connects.
- No project found advertises a wildcard/generic group. The known pattern in
  multi-client setups is per-account registration. Our installer therefore
  accepts a comma-separated UUID list and writes one Avahi service file per
  group (`home-sharing.service`, `home-sharing-2.service`, …); each phone
  picks up its own. Avahi subtype format `_<uuid>._sub._home-sharing._tcp`
  matches Avahi’s own `example.service` (`_colour._sub._ipp._tcp`).
- Practical sourcing of a group UUID: browse any Mac signed into that account
  with sharing on — `dns-sd -L "<library>" _home-sharing._tcp local.` prints
  `hG=<uuid>` in TXT. Each library additionally needs its own `hC` client id.

## 2. Receiver-side FairPlay SAP: fixed replies + echo, no server crypto

The `/fp-setup` handshake is shared between AirPlay and DAAP Home Sharing
(same `FPLY` framing, phases 1→2→3→4, same 16/142/164/32-byte messages;
AirPlay uses major version 3, iOS DAAP observed here uses version 2).

What every open-source AirPlay **receiver** does (shairport-sync, goplay2,
UxPlay, RPiPlay, pyatv — documented in detail by the Glassworks project’s
AirPlay 2 research, and independently by the castaway project):

- Message 1 (16 B, mode byte selects 0–3): reply with one of **four fixed
  142-byte canned replies**, byte-identical across all those projects
  (traced to recorded Apple-device bytes in the old `playfair` code).
  “None of the open receivers computes anything.”
- Message 2 (164 B): reply = fixed 12-byte header + **last 20 bytes of the
  request echoed verbatim**. “Contains no cryptography whatsoever.”
- Receivers check little beyond version/type/sequence bytes.
- The only real crypto on the receiver side is unwrapping the 72-byte `ekey`
  for *encrypted* AirPlay/mirroring streams (`crypto-playfair`, OmgHax
  tables). DAAP-served unprotected MP3s never need an `ekey`, so it can be
  skipped entirely — which is what our daemon does.
- Independent confirmation (PhairPlay, Apache-2.0 AirPlay 2 receiver, 2026):
  its `FairPlay.kt` implements v2 (Apple Music/iTunes audio) exactly as a
  single captured 142-byte reply with the mode byte patched at offset 13
  from `req[14]`, v3 as four per-mode replies, and phase 2 as header
  (version byte echoed from the request) + `req[144:164]` — the same
  construction as this daemon, sourced there from RPiPlay (v3) and
  shairplay's `fairplay_v2` (v2 table + version branch).
- The sender side (computing the 20-byte response to the challenge) is the
  hard white-box AES/MD5 part; it lives in the phone and needs no server
  implementation. A from-scratch sender reimplementation exists
  (`fairplay-sap-core-airplay2-sender-authentication-handshake`, “recovered
  by reverse engineering”), confirming the sender accepts fixed/synthetic
  challenges and computes its answer from the bytes it is given.

Our daemon follows exactly this receiver pattern, adapted to DAAP v2:
synthetic/fixed 142-byte challenge with the request’s mode byte echoed at
offset 13, then the header-plus-echo 32-byte reply, connection kept alive.
Verified: iPhone completes setup, lists, and streams with no Apple host involved.
Caveat: iOS DAAP was only ever observed using mode 2. AirPlay receivers ship
four per-mode challenges; if a future iOS negotiates another mode, the echo
half still works by construction, but the challenge half may need a per-mode
template (a captured or synthetic variant per mode is the fallback).

## 3. What the DAAP-server ecosystem does instead

OwnTone (the maintained forked-daapd/mt-daapd successor) is explicit
(docs dated March 2026, and GitHub issue #1530):

- “OwnTone also can't share music via Home Sharing” — the iOS Music app is
  not a DAAP client; it speaks Home Sharing, “which hasn't been cracked” by
  the OwnTone team (i.e. no supported server implementation exists there).
- Recommended iOS paths instead:
  - **Simple DAAP Client** (App Store, magnet-magic) — “the only known iOS
    media client app which can stream from your OwnTone library directly”;
    its store listing explicitly says it listens to daapd servers “like
    mt-daapd, not containing iTunes” via Bonjour DAAP. Reviews are poor
    (buggy, slow) but it proves plain-DAAP-to-iPhone works today with zero
    Home Sharing machinery.
  - OwnTone web interface in Safari.
  - MPD client apps with local playback (e.g. Rigelian) — **OwnTone only**;
    mt-daapd has no MPD listener.
  - VLC (or any player) opening OwnTone’s `http://host:3689/stream.mp3`
    HTTP stream endpoint — again an OwnTone feature; with mt-daapd the
    equivalent is opening a direct item URL (`/databases/1/items/<id>.mp3`).
- Desktop iTunes/Music.app remains a plain DAAP client for both servers
  (that’s the client this repo’s original patch targeted).

## 4. The authorized/token endpoints: no prior art; guest construction is ours

`/authorized-dsids-update` (`aeAU` DMAP: status, revision, record count, list
of `aeDR` DSIDs) and `/get-authorized-account-token` (`aeTK`: status, `aeDR`,
`aeTS`, 130-byte `aeTD` token) exist only in Apple’s Home Sharing stacks;
AirPlay receivers never implement them. No public server implementation was
found. Our guest replacements — empty DSID list (`mrco=0`) and status-only
token response — were constructed from the captured DMAP structure (tags and
lengths only) and verified: the iPhone accepts them and plays unprotected
files. This is also what removes the need to embed/embed-leak any account
DSID or token in a distributable patch. Long-term behaviour (whether iOS
re-asks per session and always tolerates guest answers) is observed-working
but not proven over weeks; the failure mode to watch is a picker disconnect
right after the token call in the daemon log.

## 5. Bottom line for this repo

- The group-UUID requirement is Apple’s discovery design, not something to
  “fix” in the daemon. Multi-account support = advertise each account’s
  group (done in `apply_patch.sh`); a universal/wildcard group does not exist.
- The receiver-side SAP pattern (fixed challenge + echo reply) is the
  established open-source approach (shairport-sync et al.); our daemon
  applies the DAAP-v2 instance of it and is verified standalone on iOS.
- If stock Music.app compatibility ever breaks (new iOS mode, token
  revalidation), fallbacks in order: per-mode challenge templates (section 2),
  then Simple DAAP Client / direct-URL playback (section 3), then the
  Mac-oracle relay as a diagnostic last resort.

## 6. True guest share search (2026-12-24): variant matrix, no wildcard exists

GitHub-wide search found **no** Home Sharing server implementation and no
wildcard/guest discovery trick: libdmapsharing/dmapd are plain-DAAP only,
OwnTone declines Home Sharing entirely, and the pre-2011 passwordless iOS
DAAP sharing (“More > Shared”) was removed when Home Sharing replaced it.
Apple’s DNS-SD docs confirm subtype browsing is a filter: browsing
`_type._tcp` finds all instances; browsing `_type._tcp,_subtype` finds only
instances registered with that subtype.

Lab variant matrix (same daemon/TXT, only subtype/`hG` changed; picker checks
on iPhone, PCloud NAS entry ignored):

| Variant | Subtype | TXT `hG` | In picker? | Plays? |
| --- | --- | --- | --- | --- |
| A (×2 random UUIDs) | random | random | No | — |
| B | **real group** | random | **Yes** | **Yes** |
| C | random | **real group** | No | — |
| E | *none* (plain type only) | *absent* | No (visible in generic browse only) | — |

Conclusion: the iPhone Music picker browses **only** its own account’s
subtype (`_<group>._sub._home-sharing._tcp`); the `hG` TXT value is not
consulted for listing or playback. A server therefore cannot be discoverable
by an unknown account without registering that account’s subtype — “true
guest” (no UUID knowledge) is impossible for the stock picker. The maximum
generality is one registered subtype per account (installer accepts a
comma-separated UUID list and writes one Avahi service per group), or
clients that bypass the picker (Simple DAAP Client, direct URLs).

**Redo with Tailscale off + fresh instance names (cache-busting), and the
wildcard exception.** Tailscale on the Mac interfered with earlier results
(and same-name registrations retain mDNS cache entries ~120 s, which faked
one early “random UUID works” pass). Clean matrix, fresh names:
real-subtype+random-`hG` lists and plays; random-subtype (± either `hG`)
invisible; no-subtype invisible — subtype remains the sole filter.
**Wildcard exception (verified):** a tiny custom mDNS responder that
answers *any* `_*._sub._home-sharing._tcp` query with a PTR (+SRV/TXT/A
bundle) to the one library instance makes the stock picker list and play
the library with no per-account UUID configured (`tests/wildcard-mdns.py`;
Mac test host shares UDP 5353 with the system responder, so probabilities
vary there — NAS/Linux is the clean deployment). This is a discovery-layer
bypass: the phone’s subtype query is answered by our responder instead of
by a registration for its group.

## Sources

- OwnTone docs, “Listening on your Mobile Device” (iOS: Simple DAAP Client;
  Home Sharing unsupported): http://owntone.github.io/owntone-server/audio-outputs/mobile
- OwnTone docs, “Streaming” (`stream.mp3`, VLC): http://owntone.github.io/owntone-server/audio-outputs/streaming
- OwnTone issue #1530, “Does not support the Music app on iPad?”:
  https://github.com/owntone/owntone-server/issues/1530
- Glassworks AirPlay 2 research (receiver `/fp-setup` answers, mode table,
  hashes, licence/provenance notes):
  https://github.com/GlassworksHQ/glassworks/blob/main/docs/research/airplay2.md
- castaway issue #39, FairPlay-SAP / ekey unwrap record:
  https://github.com/schlarpc/castaway/issues/39
- PhairPlay (Apache-2.0 AirPlay 2 receiver; `FairPlay.kt` v2/v3 fp-setup):
  https://github.com/mazer666/PhairPlay
- FairPlay SAP handshake documentation (sender side, white-box):
  https://github.com/objevovat/fairplay-sap-core-airplay2-sender-authentication-handshake/blob/main/docs/03-the-handshake.md
- AirPlay pairing-process write-up (FPLY framing, m4 echo construction):
  https://air-display.github.io/airplay-internal/pairing_process.html
- Apple Support, Home Sharing requirements (same Apple ID on all devices):
  https://support.apple.com/en-us/108958
- Avahi `example.service` (subtype format `_colour._sub._ipp._tcp`):
  https://github.com/avahi/avahi/blob/master/avahi-daemon/example.service
- Simple DAAP Client (App Store listing; mt-daapd support statement):
  https://apps.apple.com/us/app/simple-daap-client/id369605270
- Local evidence: `AGENTS.md`, `howto.md`, `tests/README.md`,
  `tests/home-sharing-observations.md` in this repo.
- Evaluated, not applicable: MediaShare (iOS SwiftUI app serving the phone's
  *photo* library over plain HTTP/`NWListener` with a `.local` hostname; no
  DAAP, `_home-sharing`, DMAP or fp-setup code):
  https://github.com/isacjoseph2006/MediaShare
