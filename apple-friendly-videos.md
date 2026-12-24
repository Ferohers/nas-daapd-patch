# Preparing Videos for Apple Home Sharing (Direct Play)

Our NAS plays videos **directly** without transcoding, because its CPU and memory are too small to convert video on the fly. That means every video file needs to already be in a format that iPhones, iPads, Macs, and Apple TVs can play natively.

If a file is in the wrong format (for example `.avi`, `.mkv`, or an unsupported codec inside `.mov`/`.mp4`), Apple's Music/TV apps will not play it.

> **Important:** Only personal, unprotected videos (family recordings, phone/camera clips, digitized VHS tapes) are supported. Apple DRM-protected files are skipped automatically.

---

## Target Format (What Always Works)

| Setting | Best compatibility (all Apple devices) | Smaller files (newer Apple devices) |
| :--- | :--- | :--- |
| **Container** | `.mp4` or `.m4v` | `.mp4` or `.m4v` |
| **Video codec** | **H.264** (`avc1`), 8-bit `yuv420p` | **HEVC / H.265** (**must be tagged `hvc1`**, not `hev1`) |
| **Audio codec** | **AAC-LC**, stereo, 48 kHz, 128–192 kbps | **AAC-LC**, stereo, 48 kHz, 128–192 kbps |
| **Streaming flag** | **Web Optimized / `faststart`** enabled | **Web Optimized / `faststart`** enabled |

- Choose **H.264** if older iPhones, iPads, or Macs (before ~2017) will watch.
- Choose **HEVC (`hvc1`)** for iPhone 7+, modern Macs, and Apple TV 4K — files are roughly **half the size** for the same quality, which helps a lot for long VHS captures.
- Always enable **Web Optimized / `faststart`**. It moves the video index (`moov` atom) to the front of the file so playback starts immediately over Wi-Fi.

---

## What to Do for Each File Type

| Starting file | What to do |
| :--- | :--- |
| **`.mp4` / `.m4v` from a phone or camera** | Usually already ready. Test it in QuickTime Player on a Mac. If it starts slowly over the network, remux with `faststart`. If it uses `hev1`, retag to `hvc1`. |
| **`.mov` from iPhone / camera** | Usually already H.264 or HEVC + AAC. Fast remux to `.mp4` with `faststart` (takes seconds, no quality loss). If it's old ProRes/DV/Motion JPEG, convert it. |
| **`.mkv`** | Apple apps cannot open `.mkv`. If the video inside is already H.264/HEVC and audio is AAC, do a fast remux to `.mp4` (no quality loss). If audio is AC3/DTS/FLAC or video is VP9/AV1/Xvid, convert it. |
| **Old `.avi` (DivX, Xvid, DV, MJPEG)** | Always **convert** to H.264 + AAC `.mp4`. |
| **Digitized VHS tapes** | Convert to H.264 or HEVC (`hvc1`) + AAC `.mp4` with **deinterlacing** turned on (removes horizontal combing lines during motion). |

---

## Option 1: Easy Way (HandBrake — Free App)

Download **HandBrake** (Mac, Windows, or Linux). It works well for `.avi`, `.mkv`, `.mov`, `.mp4`, and VHS captures.

1. Open your video in HandBrake.
2. **Preset:** pick **General → Fast 1080p30** (or **Fast 720p30** / **Fast 480p30** for VHS and older SD footage).
3. **Summary tab:**
   - Format: **MP4**
   - Check **Web Optimized** (this enables `faststart`)
4. **Dimensions tab:** leave resolution as source (do not upscale VHS tapes).
5. **Filters tab (VHS / interlaced footage only):**
   - Set **Deinterlace** to **Decomb** (Default). Leave off for progressive phone clips.
6. **Video tab:**
   - Video Encoder: **H.264 (x264)** for maximum compatibility, or **H.265 (x265)** for smaller files on newer Apple devices (note: HandBrake uses Apple-friendly `hvc1` automatically for MP4/M4V only if checked/modern version; verify with `ffprobe` below if unsure).
   - Quality: **RF 20** for H.264, or **RF 22–24** for H.265.
   - Framerate: **Same as source**.
7. **Audio tab:**
   - Codec: **AAC**, Mixdown: **Stereo**, Bitrate: **160** or **192** kbps.
8. **Save As:** name it cleanly ending in `.mp4` (e.g., `1998-07 - Parents Vacation.mp4`) and click **Start**.

> Tip: In HandBrake you can drop a whole folder of videos and click **Add to Queue** to convert them all overnight.

---

## Option 2: Fast / Batch Way (`ffmpeg` on Mac or Linux)

Install `ffmpeg` if you don't have it (on macOS: `brew install ffmpeg`).

### A. Quick check — see what's inside a file
```bash
ffprobe -v error -show_entries stream=codec_type,codec_name,codec_tag_string,pix_fmt,width,height,channels -of compact input.mkv
```
- If video shows `h264` + `yuv420p` and audio shows `aac`: use **B** (instant copy).
- If video shows `hevc` + `hev1` and audio shows `aac`: use **C** (instant retag to `hvc1`).
- Otherwise (old `.avi`, `mpeg4`/`xvid`/`dvvideo`, `ac3`/`dts`/`mp3` audio, `yuv420p10le`, etc.): use **D** or **E**.

### B. Instant remux (`.mkv`, `.mov`, or `.mp4` already H.264/hvc1 + AAC)
No re-encoding, no quality loss, finishes in seconds:
```bash
ffmpeg -i input.mkv -map 0:v:0 -map 0:a:0 -c copy -movflags +faststart output.mp4
```

### C. Fix HEVC `hev1` tag to Apple-friendly `hvc1` (no quality loss)
```bash
ffmpeg -i input.mp4 -map 0:v:0 -map 0:a:0 -c copy -tag:v hvc1 -movflags +faststart output.mp4
```

### D. Convert anything (old `.avi`, `.mkv`, `.mov`) to universal H.264 + AAC
Works on every Apple device (old and new):
```bash
ffmpeg -i input.avi \
  -map 0:v:0 -map 0:a:0 \
  -c:v libx264 -profile:v high -level:v 4.1 -pix_fmt yuv420p -crf 20 -preset medium \
  -c:a aac -b:a 192k -ac 2 -ar 48000 \
  -movflags +faststart \
  output.mp4
```
*(If a file has no audio track, remove `-map 0:a:0` and replace the `-c:a ...` line with `-an`.)*

### E. Convert to HEVC (`hvc1`) for smaller files on newer Apple devices
```bash
ffmpeg -i input.avi \
  -map 0:v:0 -map 0:a:0 \
  -c:v libx265 -tag:v hvc1 -pix_fmt yuv420p -crf 24 -preset medium \
  -c:a aac -b:a 192k -ac 2 -ar 48000 \
  -movflags +faststart \
  output.mp4
```

### F. Old interlaced VHS captures
Add `-vf yadif` to either command **D** or **E** to remove horizontal combing lines:
```bash
ffmpeg -i vhs_capture.avi \
  -vf yadif \
  -map 0:v:0 -map 0:a:0 \
  -c:v libx264 -profile:v high -level:v 4.1 -pix_fmt yuv420p -crf 20 -preset medium \
  -c:a aac -b:a 192k -ac 2 -ar 48000 \
  -movflags +faststart \
  vhs_capture.mp4
```

### Batch convert a folder of `.avi` files (macOS / Linux)
```bash
mkdir -p converted
for f in *.avi; do
  ffmpeg -i "$f" \
    -map 0:v:0 -map 0:a:0 \
    -c:v libx264 -profile:v high -level:v 4.1 -pix_fmt yuv420p -crf 20 -preset medium \
    -c:a aac -b:a 192k -ac 2 -ar 48000 \
    -movflags +faststart \
    "converted/${f%.*}.mp4"
done
```
*(Replace `*.avi` with `*.mkv` or `*.mov` as needed.)*

---

## Subtitles (Optional)

Separate `.srt` files next to the video won't be picked up automatically by Home Sharing. If you need subtitles inside an `.mp4`:
```bash
ffmpeg -i input.mp4 -i subs.srt -c copy -c:s mov_text -movflags +faststart output.mp4
```

---

## Poster / Cover Art (Optional)

You **do not** have to add a poster — if a video has no artwork, the NAS automatically generates a clean **2:3 title card** showing the video's cleaned name, category badge (**MOVIE** / **TV SHOW** / **MUSIC VIDEO** / **HOME VIDEO**), duration, and HD/codec badge so every tile is readable right away in the TV app.

If you want real posters to appear on the tiles instead:

1. **Quick sidecar image (no tools needed):** save a JPEG or PNG with the **same base name** next to the video (e.g., `Spider-Man.jpg` next to `Spider-Man.mp4`). Supports `.jpg`, `.jpeg`, `.png` (up to 8 MB).
2. **Auto-fetch poster & clean filename online — run on your Mac/PC, NOT on the NAS (zero API key, zero re-encoding):**
   ```bash
   python3 tools/tag-video.py "Spider-Man.Brand.New.Day.2026.1080p.mp4" --rename
   python3 tools/tag-video.py "Paradise 2025.S01E01.Wildcat is Down.mp4" --rename
   python3 tools/tag-video.py /Volumes/Public/Movies --yes --rename --in-place
   ```
   - Looks up official titles, years, episode names, and vertical posters online (**TVmaze** for TV shows, **IMDb** suggestion API for movies — no API key needed; optional `--tmdb-key` / `TMDB_API_KEY` supported).
   - Add `--dry-run` to preview matches first, `--sidecar` to only save `<video>.jpg` without rewriting the video, or `--offline --poster cover.jpg` for home videos.
   - With `ffmpeg` installed, embeds the poster + category tags via `-c copy -movflags +faststart` (zero quality loss). Without `ffmpeg`, saves the sidecar image right next to the file so the NAS picks it up automatically.
3. **Or folder-level cover** (for folders holding a single movie/series):
   `cover.jpg`, `folder.jpg`, `Cover.jpg`, `Folder.jpg`, `front.jpg`, `album.jpg`, `cover.png`, `folder.png` (up to 8 MB).

Priority order: **embedded poster (`covr`) → per-file sidecar (`Movie.jpg`) → folder cover (`cover.jpg`) → auto-generated title card**.

---

## Choosing a Category: Folders (Easiest) or Tags

The **easiest** way is to put untagged `.mp4` / `.m4v` / `.mov` files inside named folders under `Public`:

| Folder name (case-insensitive) | Where it appears |
| :--- | :--- |
| `Movies/` (or `Movie/`, `Films/`) | TV app → **Movies** |
| `TV-Series/` (or `TV Series/`, `TV-Shows/`, `TV Shows/`, `Series/`, `TV/`) | TV app → **TV Shows** |
| `Music-Videos/` (or `Music Videos/`, `Clips/`) | Music app → **Music Videos** |
| `Home-Videos/` (or `Home Videos/`, `Family/`) | TV app → **Movies** |

*(Untagged files outside those folders default to **Movies**.)*

If a file already has an explicit MP4 `stik` (Media Kind) tag (set by `tools/tag-video.py`, **Subler**, or **MetaZ**), the tag takes priority over the folder name:

| Media Kind | `stik` value | Where it appears |
| :--- | :--- | :--- |
| **Movie** | `9` | TV app → **Movies** |
| **Home Video** | `14` | TV app → **Movies** |
| **TV Show** | `10` | TV app → **TV Shows** |
| **Music Video** | `6` | Music app → **Music Videos** |

After adding, moving, or re-tagging videos on the NAS, click **Re-index** so the library refreshes.

---

## Checklist Before Copying to the NAS

- [ ] File ends in **`.mp4`** or **`.m4v`**.
- [ ] Video is **H.264 (`avc1`)** or **HEVC (`hvc1`)** — not `hev1`, Xvid, DivX, or DV.
- [ ] Audio is **AAC-LC** (stereo).
- [ ] **Web Optimized / `faststart`** is enabled.
- [ ] Plays cleanly in **QuickTime Player** on a Mac with sound and smooth seeking.
- [ ] Clean, descriptive filename (e.g., `1995-08 - Family Summer.mp4`) — keep originals backed up separately until you've tested playback!
