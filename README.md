# Seagate Personal Cloud `mt-daapd` Patch for Modern macOS Music.app

Fixes DAAP discovery, library/playlist loading, album artwork, and audio playback between Seagate Personal Cloud (NAS OS 4.3.19.7, `mt-daapd 0.2.4.2`, Marvell Armada 370 ARMv7l, 512 MB RAM) and modern macOS **Music.app** (tested on macOS 27.2.1 / Music 1.7.2).

## Root Causes Fixed
1. **Missing `Database ID` in Avahi `_daap._tcp` TXT record**: Modern Music.app aborted on `Assertion failure: (domainInfo->persistentID != 0)` before opening any TCP connection. Fixed in `/etc/avahi/services/daap.service` and persisted in `unicorn/network/bonjour/itunes.py`.
2. **Broken HTTP `Range` / `206 Partial Content` streaming**: `mt-daapd 0.2.4.2` returned `200 OK` (full file) for `Range: bytes=0-1`, ignored range end offsets, and sent an off-by-one `Content-Range`, causing AVPlayer / CoreMedia to fail playback (`CoreMediaErrorDomain -1002`). Replaced with full RFC 7233 64-bit `Range` + `206` + `416` + `HEAD` + standard audio MIME types.
3. **Album Artwork (`/databases/1/items/<id>/extra_data/artwork`)**: Extracts embedded ID3v2 `APIC` (MP3), MP4 `covr` (M4A/MP4), or folder cover images (`cover.jpg`, `folder.jpg`, etc.), returning `200 OK` or `204 No Content` instead of `400 Invalid Request`.
4. **Modern DAAP metadata & queries**:
   - Base playlist flag `abpl=1` + `mpco=0`
   - Album Artist (`asaa` from ID3 `TPE2` / MP4 `aART`), `aeMK=1`, `aeMk=1`, `asgr=0`
   - Multi-term DAAP queries, hyphenated field names (`com.apple.itunes.extended-media-kind`), `@` operator, `Music` User-Agent URL decoding
5. **Playlist support (`.m3u`, `.m3u8`, `.pls`, `.xspf`)**: Enabled via `process_m3u 1` (persisted in `unicorn/multimedia/itunes.py`) with UTF-8 BOM, Windows backslash, `file://`, and `%XX` decoding support. Re-indexing happens on startup / `SIGHUP` (`ngc --start mt-daapd/reload`) — no background `inotify` CPU overhead.
6. **64-bit Large File Support**: Statically linked ARMv7 `musl` binary uses native 64-bit `off_t`/`stat64`, eliminating `lstat failed: Value too large for defined data type` on >2 GB files.
7. **Multi-share `mp3_dir` & graceful `SIGTERM` shutdown**.

## Apply
```bash
scp out/mt-daapd apply_patch.sh revert_patch.sh altan@192.168.1.35:/tmp/
ssh -t altan@192.168.1.35 "sudo sh /tmp/apply_patch.sh /tmp/mt-daapd"
```

## Rollback
```bash
ssh -t altan@192.168.1.35 "sudo sh /tmp/revert_patch.sh"
```
All factory originals are preserved in `/root/daapd_backup_orig/`.

## Test on a Mac before installing on the NAS

[Run the ARMv7 binary in a diskless lab, check DAAP and verify playback](tests/README.md). The lab uses one sample MP3 and leaves the NAS unchanged. iPhone Music now works standalone against the patched daemon (no Mac needed): it requires a Home Sharing advertisement plus constructed FairPlay SAP replies in `mt-daapd` itself — round one is a synthetic challenge with the mode byte echoed, round two echoes request bytes 144–163 per the SAP m4 construction, and the authorized/token calls get guest responses (no account DSID/token involved). Verified playing on iPhone Music against the lab build; `apply_patch.sh` installs the `_home-sharing` advertisement alongside the binary. See [the lab notes](tests/README.md) and `AGENTS.md`.
