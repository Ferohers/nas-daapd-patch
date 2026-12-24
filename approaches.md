# Approaches: NAS library on iPhone — with/without the group UUID

Constraint proved by experiment (see `research-home-sharing.md` §6): the stock
iOS Music picker browses **only** its own account’s
`_<group>._sub._home-sharing._tcp` subtype. The `hG` TXT value is not consulted
for listing or playback. No wildcard/guest subtype exists.

Scope (owner-approved): only approaches that serve the NAS library to the
**stock iPhone Music app**, standalone from the NAS. Client workarounds,
direct-URL playback and Mac-dependent relays are out of scope and were
removed from this plan (they remain documented in `research-home-sharing.md`
as prior-art survey only).

## Decision table

| # | Approach | Stock Music app? | UUID needed? | Mac on? | Status |
|---|----------|------------------|--------------|---------|--------|
| 1 | Per-account subtypes on the NAS (multi-group installer) | Yes | Yes — one per phone/account (one-time) | No | **Implemented + verified** |
| 2 | One household Home Sharing account (wife’s phone signs HS into your Apple ID) | Yes | Only yours | No | Documented; no code |
| 3 | Correct subtype, arbitrary `hG` | Yes | Subtype UUID still yes | No | Verified behaviour (not a bypass) |
| 4 | Wildcard mDNS responder on the NAS (answers any subtype query) | Yes | **No** | No | **Verified (lab + iPhone, fresh instance name, Tailscale off): listed + played via wildcard only.** NAS/Linux deployment test pending |

## 1. Per-account subtypes on the NAS (recommended)

The NAS advertises one `_home-sharing` service **per Apple Account group**.
Each phone sees only its own entry; both play the same library from the same daemon.

Find each account’s UUID once (from a Mac signed into that account with
sharing on: `dns-sd -L "<library>" _home-sharing._tcp local.` → `hG=<uuid>`),
then install with a comma-separated list:

```sh
scp out/mt-daapd.new apply_patch.sh revert_patch.sh altan@192.168.1.35:/tmp/
ssh -t altan@192.168.1.35 "sudo sh /tmp/apply_patch.sh /tmp/mt-daapd.new <uuid-a>,<uuid-b>"
```

This writes `home-sharing.service` + `home-sharing-2.service` (same name/port,
different subtype and `hG`). Verify from the Mac:

```sh
dns-sd -B _home-sharing._tcp local.     # PCloud listed once, generically
python3 tests/check_daap.py 192.168.1.35 --port 3689
```

Trade-off: every new account needs its UUID added (one installer re-run).
No wildcard is possible — proven by the variant matrix in
`research-home-sharing.md` §6.

## 2. One household Home Sharing account

iOS Home Sharing sign-in is separate from the phone’s main iCloud account
(Settings → Music → Home Sharing → Sign In). If your wife’s phone signs into
Home Sharing with **your** Apple ID, her group UUID becomes yours and method 1
with a single UUID covers both phones automatically.

Trade-offs: Home Sharing purchases/authorized content follow the signed-in
Home Sharing account; she may prefer her own account for that. Nothing to
install — this is purely a phone setting.

## 3. Correct subtype, arbitrary `hG` (finding, not a bypass)

Experimentally, the picker and playback ignore the `hG` TXT value entirely:
real subtype + random `hG` lists and plays; random subtype + real `hG` is
invisible. Useful simplification only: the *subtype* is the one thing that
must match. It does not remove the UUID requirement. (Keep publishing the
correct `hG` anyway — other clients may consult it.)

## 4. Wildcard mDNS responder on the NAS (verified, no UUID)

Status: **verified end-to-end (2026-12-24)** — fresh instance name, lab’s
normal registration removed, Tailscale off: “DAAP ARM Lab W” listed in the
stock picker and played (daemon log: session from the phone, full track
streamed). Two bugs were found and fixed en route: response `qd` count must
match the echoed question, and SRV/TXT name matching is case-insensitive.
On a Mac the responder shares UDP 5353 with the system mDNSResponder
(reuseport lottery), so NAS/Linux (Avahi + responder fan-out) is the clean
deployment target.

Run it on the NAS (Python 2.7; script: `tests/wildcard-mdns.py`):

```sh
# on the Mac:
scp tests/wildcard-mdns.py altan@192.168.1.35:/tmp/
# on the NAS (check hostname first: hostname):
ssh -t altan@192.168.1.35
sudo sh -c 'FP_INSTANCE=PCloud FP_HOSTNAME=$(hostname).local nohup python2.7 /tmp/wildcard-mdns.py <your-group-uuid> 3689 192.168.1.35 >/tmp/wildcard.log 2>&1 &'
```

Then any phone (any Apple Account) should list **PCloud** in the picker.
Stop test: `sudo pkill -f wildcard-mdns`. Persistence across NAS reboot is
not yet wired (manual nohup) — wire via the NAS startup path once the
on-NAS test passes.

## Recommendation

**Approach 4** (wildcard responder) is the only route that needs no UUID
per account — pending the on-NAS test above. **Approach 1** with both UUIDs
(permanent, stock app, no Mac) is the proven fallback, or **Approach 2** if
you prefer a single household Home Sharing sign-in.
Details and evidence: `research-home-sharing.md`; install steps: `howto.md`.
