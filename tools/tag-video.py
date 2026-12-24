#!/usr/bin/env python3
"""Lightweight poster & Apple Home Sharing metadata applier for MP4/M4V/MOV.

Zero re-encoding! Uses stdlib Python 3 (+ ffmpeg/ffprobe if installed on your Mac).
If ffmpeg is NOT installed, it still saves a sidecar poster (<video>.jpg / .png)
right next to the video so the patched NAS mt-daapd picks it up automatically.

Examples:
    python3 tools/tag-video.py "Spider-Man.mp4" --poster poster.jpg --type movie
    python3 tools/tag-video.py "Paradise.S01E01.mp4" --type tv --show "Paradise" --season 1 --episode 1
    python3 tools/tag-video.py "Vacation.mp4"                     # auto-detects type & grabs frame if ffmpeg exists
    python3 tools/tag-video.py /path/to/Public/TV-Series --type tv --in-place
"""
import argparse
import os
import pathlib
import shutil
import subprocess
import sys
import tempfile

VIDEO_EXTS = {".mp4", ".m4v", ".mov"}

STIK_MAP = {
    "movie": "9",
    "movies": "9",
    "film": "9",
    "tv": "10",
    "show": "10",
    "series": "10",
    "mv": "6",
    "music-video": "6",
    "musicvideo": "6",
    "home": "14",
    "home-video": "14",
    "family": "14",
}

FOLDER_TYPE_MAP = {
    "tv-series": "tv",
    "tv series": "tv",
    "tv-shows": "tv",
    "tv shows": "tv",
    "tvshows": "tv",
    "series": "tv",
    "tv": "tv",
    "movies": "movie",
    "movie": "movie",
    "films": "movie",
    "film": "movie",
    "music-videos": "mv",
    "music videos": "mv",
    "musicvideos": "mv",
    "clips": "mv",
    "home-videos": "home",
    "home videos": "home",
    "homevideos": "home",
    "family": "home",
}


def detect_type_from_path(path: pathlib.Path) -> str:
    for part in reversed(path.parent.parts):
        key = part.lower().strip()
        if key in FOLDER_TYPE_MAP:
            return FOLDER_TYPE_MAP[key]
    return "movie"


def clean_title(path: pathlib.Path) -> str:
    return " ".join(path.stem.replace(".", " ").replace("_", " ").split())


def probe_duration(ffmpeg_bin: str, video: pathlib.Path) -> float:
    ffprobe = shutil.which("ffprobe")
    if not ffprobe:
        return 0.0
    try:
        out = subprocess.check_output(
            [ffprobe, "-v", "error", "-show_entries", "format=duration",
             "-of", "default=noprint_wrappers=1:nokey=1", str(video)],
            stderr=subprocess.DEVNULL, text=True, timeout=15
        ).strip()
        return float(out) if out else 0.0
    except Exception:
        return 0.0


def grab_frame_poster(ffmpeg_bin: str, video: pathlib.Path, out_jpg: pathlib.Path, at_sec: float = None) -> bool:
    if at_sec is None:
        dur = probe_duration(ffmpeg_bin, video)
        at_sec = min(max(dur * 0.15, 3.0), 120.0) if dur > 5.0 else 1.0
    cmd = [
        ffmpeg_bin, "-y", "-ss", f"{at_sec:.2f}", "-i", str(video),
        "-frames:v", "1", "-q:v", "3",
        "-vf", "scale='min(600,iw)':-2",
        str(out_jpg)
    ]
    res = subprocess.run(cmd, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    return res.returncode == 0 and out_jpg.exists() and out_jpg.stat().st_size > 100


def process_video(video: pathlib.Path, args: argparse.Namespace, ffmpeg_bin: str) -> bool:
    if not video.is_file() or video.suffix.lower() not in VIDEO_EXTS:
        print(f"Skipping unsupported file: {video}")
        return False

    vtype = args.type or detect_type_from_path(video)
    stik = STIK_MAP[vtype]
    title = args.title if args.title and len(args.targets) == 1 else clean_title(video)

    temp_poster = None
    poster_path = pathlib.Path(args.poster).expanduser().resolve() if args.poster else None
    if poster_path and not poster_path.is_file():
        print(f"ERROR: poster file not found: {poster_path}", file=sys.stderr)
        return False

    # Look for existing sidecar poster if none specified
    if not poster_path:
        for ext in (".jpg", ".jpeg", ".png"):
            cand = video.with_suffix(ext)
            if cand.is_file():
                poster_path = cand
                print(f"  Using existing sidecar poster: {cand.name}")
                break

    # Auto-grab a frame if ffmpeg exists and no poster was provided
    if not poster_path and ffmpeg_bin and not args.no_poster:
        fd, tname = tempfile.mkstemp(suffix=".jpg")
        os.close(fd)
        temp_poster = pathlib.Path(tname)
        print(f"  Grabbing frame poster for {video.name}...")
        if grab_frame_poster(ffmpeg_bin, video, temp_poster, args.at):
            poster_path = temp_poster
        else:
            temp_poster.unlink(missing_ok=True)
            temp_poster = None
            print("  Warning: could not grab frame; continuing without poster.")

    try:
        # Sidecar-only mode if no ffmpeg OR user requested --sidecar
        if not ffmpeg_bin or args.sidecar:
            if poster_path:
                dest = video.with_suffix(poster_path.suffix.lower())
                if poster_path.resolve() != dest.resolve():
                    shutil.copy2(poster_path, dest)
                print(f"  Saved sidecar poster: {dest.name} (type={vtype} via folder/NAS)")
            else:
                print(f"  No ffmpeg installed and no poster given for {video.name}.")
                print("  Tip: pass --poster poster.jpg (or place it in Public/Movies or Public/TV-Series).")
            return True

        # Full zero-reencode remux with ffmpeg (sets metadata, stik, poster, +faststart)
        fd, out_tmp = tempfile.mkstemp(suffix=video.suffix.lower(), dir=str(video.parent))
        os.close(fd)
        out_tmp_path = pathlib.Path(out_tmp)

        cmd = [ffmpeg_bin, "-y", "-i", str(video)]
        if poster_path:
            cmd += ["-i", str(poster_path), "-map", "0:v:0", "-map", "0:a?", "-map", "0:s?", "-map", "1:0"]
        else:
            cmd += ["-map", "0"]

        cmd += ["-c", "copy"]
        if poster_path:
            cmd += ["-disposition:v:1", "attached_pic"]

        # Note: ffmpeg supports Apple 'media_type' (stik) natively in MP4/M4V muxer!
        cmd += ["-metadata", f"title={title}", "-metadata", f"media_type={stik}"]
        if args.show:
            cmd += ["-metadata", f"show={args.show}"]
        if args.season is not None:
            cmd += ["-metadata", f"season_number={args.season}"]
        if args.episode is not None:
            cmd += ["-metadata", f"episode_sort={args.episode}"]

        cmd += ["-movflags", "+faststart", str(out_tmp_path)]

        print(f"  Tagging {video.name} -> type={vtype} (stik={stik}), title={title!r}"
              + (f", poster={poster_path.name}" if poster_path else ""))
        res = subprocess.run(cmd, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, text=True)
        if res.returncode != 0:
            out_tmp_path.unlink(missing_ok=True)
            print(f"  ERROR: ffmpeg failed on {video.name}:\n{res.stderr[-500:]}", file=sys.stderr)
            return False

        if args.in_place:
            os.replace(out_tmp_path, video)
            print(f"  Updated in place: {video}")
        else:
            final_out = video.with_name(f"{video.stem}.tagged{video.suffix}")
            os.replace(out_tmp_path, final_out)
            print(f"  Wrote: {final_out}  (add --in-place to replace original)")

        return True
    finally:
        if temp_poster:
            temp_poster.unlink(missing_ok=True)


def main() -> int:
    ap = argparse.ArgumentParser(
        description="Lightweight zero-reencode poster & Home Sharing metadata applier for MP4/M4V/MOV."
    )
    ap.add_argument("targets", nargs="+", help="Video file(s) or folder(s)")
    ap.add_argument("--type", choices=["movie", "tv", "mv", "home"],
                    help="Category (defaults to folder name, else movie)")
    ap.add_argument("--poster", help="JPEG/PNG poster image (auto-grabs frame if ffmpeg is installed)")
    ap.add_argument("--no-poster", action="store_true", help="Do not grab a frame poster automatically")
    ap.add_argument("--sidecar", action="store_true",
                    help="Only save sidecar <video>.jpg/.png without remuxing")
    ap.add_argument("--at", type=float, default=None,
                    help="Seconds timestamp for auto-grabbed frame (default: 15%% of duration)")
    ap.add_argument("--title", help="Custom title (single-file mode)")
    ap.add_argument("--show", help="TV show name")
    ap.add_argument("--season", type=int, help="Season number")
    ap.add_argument("--episode", type=int, help="Episode number")
    ap.add_argument("--in-place", action="store_true", help="Replace original file atomically")
    args = ap.parse_args()

    ffmpeg_bin = shutil.which("ffmpeg")
    if not ffmpeg_bin and not args.sidecar:
        print("Note: ffmpeg not found on PATH; running in sidecar-poster mode.")

    files = []
    for t in args.targets:
        p = pathlib.Path(t).expanduser()
        if p.is_dir():
            for child in sorted(p.iterdir()):
                if child.is_file() and child.suffix.lower() in VIDEO_EXTS:
                    files.append(child)
        else:
            files.append(p)

    if not files:
        print("No MP4/M4V/MOV files found.", file=sys.stderr)
        return 1

    ok = 0
    for f in files:
        if process_video(f, args, ffmpeg_bin):
            ok += 1
    print(f"Done: {ok}/{len(files)} processed. Remember to click Re-index on the NAS.")
    return 0 if ok == len(files) else 1


if __name__ == "__main__":
    raise SystemExit(main())
