# Wildcard mDNS responder — findings and patch development plan

Goal: **one** NAS advertisement that the stock iPhone Music picker lists for
**any** Apple Account — no per-account Home Sharing group UUID configured.
This document records everything learned and specifies how the production
patch (installer + responder service on the NAS) must be built.

Reference prototype: `tests/wildcard-mdns.py` (Python 2.7/3).
Daemon prerequisites (already in `mt-daapd`): constructed SAP replies +
guest authorized/token responses — see `howto.md` §3. Discovery is the only
layer this patch changes.

## 1. Findings

### 1.1 How iOS Music discovery actually works

- The picker browses **only** `_<own-group-uuid>._sub._home-sharing._tcp`.
  It does not list plain `_daap._tcp`, and a generic `_home-sharing._tcp`
  registration with no subtype is invisible to it.
- The TXT `hG=` value is **not consulted** for listing or playback
  (real subtype + random `hG` lists and plays; random subtype + real `hG`
  is invisible).
- DNS-SD background (Apple docs / RFC 6763): browsing the primary type
  finds all instances; browsing a subtype finds only instances registered
  with that subtype. iOS uses the subtype form with its account group.

### 1.2 Variant matrix (fresh instance names, Tailscale off)

Same lab daemon/TXT, only subtype/`hG` changed; picker checks on iPhone:

| Variant | Subtype | TXT `hG` | Listed? | Plays? |
| --- | --- | --- | --- | --- |
| A2 | random `11111111-…` | same random | No | — |
| B2 | **real group** | random | **Yes** | **Yes** |
| C2 | random | **real group** | No | — |
| E2 | *none* (plain type) | *absent* | No | — |
| W | *wildcard responder* (any subtype query) | real group (ignored) | **Yes** | **Yes** |

Earlier contradictory passes were artifacts, identified and eliminated:

- **mDNS cache carryover:** reusing one instance name across variants
  (`DAAP ARM Lab`) kept the picker listing alive for ~TTL (120 s) after
  re-registration under a different subtype. All matrix results above use
  fresh instance names per variant.
- **Tailscale interference:** with Tailscale running on the advertising Mac,
  registrations intermittently never reached the phone (subtype browse and
  even resolve were flaky). Disconnecting Tailscale made the same
  registration appear immediately. **Never run discovery experiments with
  Tailscale on the advertiser host.**

### 1.3 Wildcard responder behaviour (the W row)

A tiny custom mDNS responder on UDP 5353 that answers **any**
`_*._sub._home-sharing._tcp.local` PTR query (and primary-type PTR) with:

- PTR → `PCloud._home-sharing._tcp.local` (the one real instance)
- bundled in the same packet (Avahi-style, `an=4`): SRV (host:3689), TXT, A

Verified: raw-query tests (PTR/SRV/TXT/A all answered), Mac browse, and —
decisively — stock iPhone picker listed “DAAP ARM Lab W” (fresh name, lab’s
normal registration removed) and played the track; daemon log shows the
phone session streaming the full file. No per-account UUID is configured
anywhere; the responder’s group argument only fills the ignored TXT `hG`.

Bugs found and fixed during prototyping (do not reintroduce):

1. **Header question count:** declaring `qd=0` while still echoing the
   question bytes makes strict parsers (Apple’s stack) discard the packet.
   Must set `qd` = original question count. Avahi echoes `qd=1`.
2. **Case-insensitive name matching:** query names must be lower-cased
   before comparing to the instance name, or SRV/TXT follow-ups
   (`DAAP ARM Lab.…`) never match and resolution silently fails.
3. **Bundled answers:** reply to a subtype PTR with PTR+SRV+TXT+A in one
   packet (as Avahi does); PTR-only replies were not accepted into the
   picker in prototype testing.
4. **Socket coexistence:** on macOS the responder shares UDP 5353 with
   `mDNSResponder`; with `SO_REUSEPORT` the kernel load-balances datagrams
   between sockets, so many queries/replies are lost (unpredictable test
   results). Without it, bind fails. On Linux (NAS), multicast fan-out to
   `SO_REUSEADDR` sockets joined to 224.0.0.251 delivers copies to both
   Avahi and the responder — this is the target environment; do not judge
   the responder by Mac-hosted tests alone.

### 1.4 Prior art (see `research-home-sharing.md` for full survey)

- No Home Sharing server implementation exists in the open-source DAAP
  ecosystem (OwnTone explicitly declines; libdmapsharing/dmapd are
  plain-DAAP only). No wildcard-subtype advertisement was found anywhere.
- AirPlay receivers (shairport-sync et al.) already use the fixed-reply +
  echo pattern for `/fp-setup`; PhairPlay implements v2 exactly as
  single-reply + mode-patch, matching this repo’s daemon.

## 2. Patch specification (production)

### 2.1 Responder program (`tests/wildcard-mdns.py`, deploy as-is)

Behaviour contract:

- Bind UDP 5353 (`SO_REUSEADDR`; `SO_REUSEPORT` optional), join
  224.0.0.251 on the LAN interface, answer IPv4 queries (IPv6/AAAA: TODO,
  see §4).
- For any question matching `_<anything>._sub._home-sharing._tcp.local`
  (PTR) or `_home-sharing._tcp.local` (PTR): respond with the bundle
  PTR→instance, SRV→`<hostname>:<mt-daapd-port>`, TXT (full HS TXT incl.
  `hG=` from config), A→NAS LAN IP. Header: QR+AA, `qd` = echoed question
  count, question echoed verbatim, cache-flush class, TTL 120.
- For instance SRV/TXT and hostname A questions: answer from the same data.
- Ignore known-answer suppression and all other names (let Avahi/system
  responder own them).
- Log query names/types and replies only — never payloads beyond names.
- Config via argv/env: `FP_INSTANCE` (default `PCloud` on NAS),
  `FP_HOSTNAME` (SRV target, e.g. `$(hostname).local`),
  args: `<group-uuid-for-TXT> <daemon-port> <nas-lan-ip>`.

### 2.2 Installer integration (`apply_patch.sh` — to develop)

Add an optional wildcard mode (suggest env/flag, e.g.
`HS_WILDCARD=1` with `apply_patch.sh`):

1. Copy responder to a persistent path on the NAS (investigate the right
   home first: `/lacie/var/mt-daapd/` alongside `songs.gdb` persists;
   `/usr/local/lib/` on the rootfs also survives via the existing rw-remount
   trick — pick one and document it).
2. Write a small config (group UUID for TXT, daemon port from
   `mt-daapd.conf`, instance name from `daap.service`, NAS LAN IP).
3. Start it at install time (`nohup … &`, log to
   `/var/log/wildcard-mdns.log` or the mt-daapd log location).
4. **Persistence (investigate before wiring):** how do custom services
   survive reboot on NAS OS 4.3.19.7? Candidates to check on-device:
   `ngc` module system (can a module be added?), Unicorn service hooks in
   `unicorn/network/bonjour/itunes.py` (already patched by this repo for
   `daap.service` generation — the HS file may need the same treatment so
   Unicorn regenerates it), or a startup script hook. Until verified,
   document manual restart and treat reboot persistence as untested
   (same caveat as the Avahi file).
5. When wildcard mode is on, **remove** per-group
   `home-sharing*.service` Avahi files (they would duplicate listings for
   configured accounts). `_daap` service stays untouched.
6. `revert_patch.sh`: kill the responder, remove its files/config, restore
   any backed-up `home-sharing*.service`.

### 2.3 Coexistence risks to handle

- The responder answers *every* subtype query, including those meant for
  other real Home Sharing servers on the LAN (e.g. a Mac library). Phones
  may then see the NAS instance under another server’s subtype query and
  vice versa (duplicate/confused listings). Mitigations to evaluate:
  only answer when the queried subtype is not answered by Avahi within a
  short delay (complex), or accept duplicates on multi-server LANs
  (document). Default: accept, document.
- Two responders (Avahi + wildcard) both answering SRV/TXT for *different*
  instance names is fine; same instance name must not be registered with
  Avahi while wildcard mode is on (step 5 above).
- Rate limiting: log/answer flooding protection is minimal in the
  prototype (stateless per-packet answers). Add a simple per-source cap
  if exposed beyond a trusted LAN — the service should only ever run on
  a trusted home LAN, like the rest of this patch.

## 3. Test plan (acceptance criteria)

Lab (Mac, indicative only due to §1.3.4):

- [x] Raw-client queries: random-subtype PTR → bundle `an=4`; instance
      SRV/TXT and hostname A answered.
- [x] Fresh-name instance listed + plays with normal registration removed
      and Tailscale off.
- [ ] `dns-sd -B _home-sharing._tcp,_<random>` on the Mac lists the
      instance (expected flaky on macOS — not a gate).

NAS (the real acceptance test):

- [ ] Responder binds 5353 alongside Avahi on Linux; log shows phone
      subtype queries being answered.
- [ ] Picker on **both** accounts’ phones lists PCloud; tap + play works
      on both (daemon log: sessions from both phones, full streams).
- [ ] `tests/check_daap.py 192.168.1.35` still passes (daemon unaffected).
- [ ] Reboot NAS: responder + advertisement return (persistence wired),
      or the manual restart is documented in `howto.md`.
- [ ] `revert_patch.sh` removes responder and restores prior state.

## 4. Follow-ups / open items

- IPv6: answer AAAA for the hostname and join ff02::fb; test if phones on
  IPv6-only query paths need it (Avahi currently answers AAAA for PCloud).
- Multiple instances/hostnames, config file format, log rotation.
- If a future iOS negotiates a non-mode-2 SAP challenge, revisit the
  daemon’s synthetic challenge (see `research-home-sharing.md` §2).
- Consider upstreaming the constructed-reply + guest handling to OwnTone
  (they currently decline Home Sharing entirely).
