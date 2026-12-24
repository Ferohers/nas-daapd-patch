#!/usr/bin/env python3
"""Lightweight online metadata & poster fetcher/applier for MP4/M4V/MOV videos.

RUN ON YOUR MAC / PC (against a mounted NAS share like /Volumes/Public/Movies),
NOT on the NAS itself. Zero pip installs (Python 3 stdlib only). The NAS daemon
(mt-daapd) stays pure C (333 KB static binary, zero Python, zero ffmpeg).

Automatically parses messy filenames and looks up the real official title, year,
episode name, and vertical poster online
(keyless TVmaze for TV shows + IMDb suggestion API for movies; optional TMDB key),
optionally renames the file cleanly, and applies the poster + Apple Home Sharing
metadata (embedded via ffmpeg -c copy, or saved as a <video>.jpg sidecar if ffmpeg
isn't installed).

Examples:
    python3 tools/tag-video.py "Spider-Man.Brand.New.Day.2026.1080p.mp4"
    python3 tools/tag-video.py "Paradise 2025.S01E01.Wildcat is Down.mp4"
    python3 tools/tag-video.py "My Movie.mp4" --yes --rename --sidecar
    python3 tools/tag-video.py /Volumes/Public/Movies --yes --rename --in-place
    python3 tools/tag-video.py "Old.Home.Video.mp4" --offline --poster cover.jpg --type home
"""
import argparse
import html
import json
import os
import pathlib
import re
import shutil
import subprocess
import sys
import tempfile
import urllib.error
import urllib.parse
import urllib.request

VIDEO_EXTS = {".mp4", ".m4v", ".mov"}
USER_AGENT = "Mozilla/5.0 (compatible; nas-daapd-tag-video/1.0)"

STIK_MAP = {
    "movie": "9",
    "tv": "10",
    "mv": "6",
    "home": "14",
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

# Common release/scene tokens stripped when parsing filenames for lookup
NOISE_RE = re.compile(
    r"\b("
    r"2160p|1080p|1080i|720p|576p|480p|4k|uhd|hdr10\+?|hdr|dv|dovi|"
    r"bluray|blu-ray|bdrip|brrip|remux|web-dl|webdl|webrip|web|hdrip|dvdrip|hdtv|"
    r"x264|x265|h\.?264|h\.?265|hevc|avc|av1|xvid|divx|10bit|8bit|"
    r"aac|aac2\.?0|ac3|eac3|ddp?5\.?1|dts(?:-hd)?|truehd|atmos|flac|mp3|"
    r"proper|repack|extended|unrated|directors\.?cut|imax|nf|amzn|atvp|dsnp|hmax|"
    r"yify|yts|rarbg|eztv|ettv|tgx|galaxyrg|psa|qxr|evo"
    r")\b",
    re.IGNORECASE,
)

TV_EP_RE = re.compile(r"\bS(\d{1,2})\s*E(\d{1,2})\b|\b(\d{1,2})x(\d{2})\b", re.IGNORECASE)
YEAR_RE = re.compile(r"\b(19\d{2}|20\d{2})\b")


def http_get_json(url: str, timeout: int = 12):
    req = urllib.request.Request(url, headers={"User-Agent": USER_AGENT, "Accept": "application/json"})
    with urllib.request.urlopen(req, timeout=timeout) as r:
        return json.loads(r.read().decode("utf-8", "replace"))


def download_bytes(url: str, timeout: int = 20) -> tuple:
    req = urllib.request.Request(url, headers={"User-Agent": USER_AGENT})
    with urllib.request.urlopen(req, timeout=timeout) as r:
        ct = (r.headers.get("Content-Type") or "").lower()
        data = r.read()
        ext = ".png" if "png" in ct or url.lower().split("?")[0].endswith(".png") else ".jpg"
        return data, ext


def strip_html(text: str) -> str:
    if not text:
        return ""
    return " ".join(html.unescape(re.sub(r"<[^>]+>", " ", text)).split())


def safe_filename(name: str) -> str:
    # Make filename friendly for macOS, Windows, SMB, and NAS
    name = name.replace(": ", " - ").replace(":", " - ")
    name = re.sub(r'[<>"/\\|?*\x00-\x1f]', "", name)
    name = re.sub(r"\s+", " ", name).strip(" .")
    return name


def detect_type_from_path(path: pathlib.Path) -> str:
    for part in reversed(path.parent.parts):
        key = part.lower().strip()
        if key in FOLDER_TYPE_MAP:
            return FOLDER_TYPE_MAP[key]
    return ""


def parse_filename(path: pathlib.Path, explicit_type: str = None) -> dict:
    raw = path.stem
    raw = re.sub(r"\[[^\]]*\]", " ", raw)
    # Normalize dots/underscores into spaces
    norm = re.sub(r"[._]+", " ", raw)
    norm = re.sub(r"\s+", " ", norm).strip()

    season = None
    episode = None
    m_ep = TV_EP_RE.search(norm)
    cut_pos = len(norm)
    if m_ep:
        if m_ep.group(1) and m_ep.group(2):
            season, episode = int(m_ep.group(1)), int(m_ep.group(2))
        else:
            season, episode = int(m_ep.group(3)), int(m_ep.group(4))
        cut_pos = min(cut_pos, m_ep.start())

    head = norm[:cut_pos].strip(" -()")
    year = None
    years = list(YEAR_RE.finditer(head))
    if years:
        # Take the last year in the head (keeps titles like "2001 A Space Odyssey")
        last_y = years[-1]
        if last_y.start() > 0:
            year = int(last_y.group(1))
            head = head[:last_y.start()].strip(" -()")

    head = NOISE_RE.sub(" ", head)
    head = re.sub(r"[\(\)\[\]]", " ", head)
    head = re.sub(r"\s+", " ", head).strip(" -")

    if not head:
        head = " ".join(raw.replace(".", " ").replace("_", " ").split())

    vtype = explicit_type
    if not vtype:
        if season is not None:
            vtype = "tv"
        else:
            vtype = detect_type_from_path(path) or "movie"

    return {
        "query": head,
        "year": year,
        "season": season,
        "episode": episode,
        "type": vtype,
    }


def imdb_resize_poster(url: str, width: int = 600) -> str:
    if not url:
        return ""
    if "._V1_" in url:
        return re.sub(r"\._V1_.*$", f"._V1_UX{width}_.jpg", url)
    return url


def lookup_imdb(query: str, want_type: str, year: int = None) -> list:
    if not query:
        return []
    first = query[0].lower()
    if not first.isalnum():
        first = "a"
    slug = urllib.parse.quote(query.lower())
    url = f"https://v3.sg.media-imdb.com/suggestion/{first}/{slug}.json"
    try:
        data = http_get_json(url)
    except Exception:
        return []

    movie_qids = {"movie", "tvmovie", "video", "short"}
    tv_qids = {"tvseries", "tvminiseries"}
    results = []
    for item in data.get("d", []):
        qid = (item.get("qid") or "").lower()
        if not qid:
            continue
        if want_type == "movie" and qid not in movie_qids:
            continue
        if want_type == "tv" and qid not in tv_qids:
            continue
        title = item.get("l") or ""
        if not title:
            continue
        iy = item.get("y")
        poster = imdb_resize_poster((item.get("i") or {}).get("imageUrl") or "", 600)
        score = 0
        if year and iy == year:
            score += 50
        elif year and iy and abs(iy - year) == 1:
            score += 10
        if title.lower() == query.lower():
            score += 30
        if poster:
            score += 20
        if qid == "movie" and want_type == "movie":
            score += 15
        if qid in ("tvseries", "tvminiseries") and want_type == "tv":
            score += 15
        results.append({
            "source": "IMDb",
            "type": "tv" if qid in tv_qids else "movie",
            "title": title,
            "year": iy,
            "kind": qid,
            "genre": "",
            "summary": "",
            "poster_url": poster,
            "episode_title": "",
            "_score": score,
        })
    results.sort(key=lambda x: x["_score"], reverse=True)
    return results[:6]


def lookup_tvmaze(query: str, year: int = None, season: int = None, episode: int = None) -> list:
    if not query:
        return []
    url = f"https://api.tvmaze.com/search/shows?{urllib.parse.urlencode({'q': query})}"
    try:
        items = http_get_json(url)
    except Exception:
        return []

    results = []
    for entry in items[:8]:
        sh = entry.get("show") or {}
        name = sh.get("name") or ""
        if not name:
            continue
        prem = sh.get("premiered") or ""
        sy = int(prem[:4]) if len(prem) >= 4 and prem[:4].isdigit() else None
        img = sh.get("image") or {}
        poster = img.get("original") or img.get("medium") or ""
        genres = ", ".join(sh.get("genres") or [])
        summary = strip_html(sh.get("summary") or "")
        score = float(entry.get("score") or 0) * 10
        if year and sy == year:
            score += 60
        elif year and sy and abs(sy - year) == 1:
            score += 15
        if name.lower() == query.lower():
            score += 25
        if poster:
            score += 15
        results.append({
            "source": "TVmaze",
            "type": "tv",
            "show_id": sh.get("id"),
            "title": name,
            "year": sy,
            "kind": "tvSeries",
            "genre": genres,
            "summary": summary,
            "poster_url": poster,
            "episode_title": "",
            "_score": score,
        })
    results.sort(key=lambda x: x["_score"], reverse=True)
    results = results[:5]

    # Fetch exact episode title/summary for top match when SxxExx is known
    if results and season is not None and episode is not None and results[0].get("show_id"):
        ep_url = (
            f"https://api.tvmaze.com/shows/{results[0]['show_id']}/episodebynumber"
            f"?season={season}&number={episode}"
        )
        try:
            ep = http_get_json(ep_url)
            if ep.get("name"):
                results[0]["episode_title"] = ep["name"]
            if ep.get("summary"):
                results[0]["summary"] = strip_html(ep["summary"])
        except Exception:
            pass
    return results


def lookup_tmdb(query: str, want_type: str, api_key: str, year: int = None,
                season: int = None, episode: int = None) -> list:
    endpoint = "tv" if want_type == "tv" else "movie"
    params = {"api_key": api_key, "query": query}
    if year:
        params["first_air_date_year" if endpoint == "tv" else "year"] = str(year)
    url = f"https://api.themoviedb.org/3/search/{endpoint}?{urllib.parse.urlencode(params)}"
    try:
        data = http_get_json(url)
    except Exception:
        return []
    results = []
    for item in data.get("results", [])[:5]:
        title = item.get("name") if endpoint == "tv" else item.get("title")
        date = (item.get("first_air_date") if endpoint == "tv" else item.get("release_date")) or ""
        iy = int(date[:4]) if len(date) >= 4 and date[:4].isdigit() else None
        pp = item.get("poster_path")
        poster = f"https://image.tmdb.org/t/p/w780{pp}" if pp else ""
        ep_title = ""
        summary = item.get("overview") or ""
        if endpoint == "tv" and season is not None and episode is not None and item.get("id"):
            eu = (f"https://api.themoviedb.org/3/tv/{item['id']}/season/{season}/episode/{episode}"
                  f"?api_key={urllib.parse.quote(api_key)}")
            try:
                ep = http_get_json(eu)
                ep_title = ep.get("name") or ""
                if ep.get("overview"):
                    summary = ep["overview"]
            except Exception:
                pass
        results.append({
            "source": "TMDB",
            "type": endpoint,
            "title": title or query,
            "year": iy,
            "kind": endpoint,
            "genre": "",
            "summary": summary,
            "poster_url": poster,
            "episode_title": ep_title,
            "_score": item.get("popularity") or 0,
        })
    return results


def lookup_metadata(parsed: dict, tmdb_key: str = "") -> list:
    q = parsed["query"]
    y = parsed["year"]
    t = parsed["type"]
    s, e = parsed["season"], parsed["episode"]

    if tmdb_key and t in ("movie", "tv"):
        hits = lookup_tmdb(q, t, tmdb_key, y, s, e)
        if hits:
            return hits
    if t == "tv":
        hits = lookup_tvmaze(q, y, s, e)
        if hits:
            return hits
        return lookup_imdb(q, "tv", y)
    if t == "movie":
        hits = lookup_imdb(q, "movie", y)
        if hits:
            return hits
        # Retry without year or fallback to TVmaze in case it's a series misnamed without S01E01
        return lookup_imdb(q, "tv", y)
    return []


def format_target_stem(meta: dict, parsed: dict) -> str:
    title = meta["title"]
    year = meta.get("year") or parsed.get("year")
    if meta["type"] == "tv" and parsed.get("season") is not None and parsed.get("episode") is not None:
        base = f"{title} ({year})" if year else title
        se = f"S{parsed['season']:02d}E{parsed['episode']:02d}"
        ep_title = meta.get("episode_title") or ""
        return safe_filename(f"{base} - {se} - {ep_title}" if ep_title else f"{base} - {se}")
    return safe_filename(f"{title} ({year})" if year else title)


def choose_match(matches: list, auto_yes: bool):
    if not matches:
        return None
    for idx, m in enumerate(matches, 1):
        yr = f" ({m['year']})" if m.get("year") else ""
        ep = f" | {m['episode_title']}" if m.get("episode_title") else ""
        po = "poster" if m.get("poster_url") else "no poster"
        print(f"  [{idx}] {m['title']}{yr} [{m['kind']}, {m['source']}, {po}]{ep}")
    if auto_yes:
        return matches[0]
    while True:
        try:
            ans = input(f"Pick [1-{len(matches)}], 0 to skip, Enter for [1]: ").strip()
        except EOFError:
            return None
        if ans == "":
            return matches[0]
        if ans == "0":
            return None
        if ans.isdigit() and 1 <= int(ans) <= len(matches):
            return matches[int(ans) - 1]


def process_video(video: pathlib.Path, args: argparse.Namespace, ffmpeg_bin: str) -> bool:
    if not video.is_file() or video.suffix.lower() not in VIDEO_EXTS:
        print(f"Skipping unsupported file: {video}")
        return False

    parsed = parse_filename(video, args.type)
    if args.query:
        parsed["query"] = args.query
    if args.season is not None:
        parsed["season"] = args.season
    if args.episode is not None:
        parsed["episode"] = args.episode
    if args.year is not None:
        parsed["year"] = args.year

    print(f"\nFile:   {video.name}")
    ep_info = (f" S{parsed['season']:02d}E{parsed['episode']:02d}"
               if parsed["season"] is not None and parsed["episode"] is not None else "")
    print(f"Parsed: query={parsed['query']!r} year={parsed['year']} type={parsed['type']}{ep_info}")

    meta = None
    if args.offline or parsed["type"] in ("home", "mv"):
        title = args.title or parsed["query"]
        meta = {
            "source": "local",
            "type": parsed["type"],
            "title": title,
            "year": parsed["year"],
            "genre": "",
            "summary": "",
            "poster_url": "",
            "episode_title": "",
        }
    else:
        matches = lookup_metadata(parsed, args.tmdb_key)
        if not matches:
            print("  No online match found.")
            if not args.poster:
                return False
            meta = {
                "source": "local",
                "type": parsed["type"],
                "title": args.title or parsed["query"],
                "year": parsed["year"],
                "genre": "",
                "summary": "",
                "poster_url": "",
                "episode_title": "",
            }
        else:
            meta = choose_match(matches, args.yes)
            if not meta:
                print("  Skipped.")
                return False

    if args.title and len(args.targets) == 1:
        meta["title"] = args.title
    if args.show:
        meta["title"] = args.show
    if args.type:
        meta["type"] = args.type

    vtype = meta["type"]
    stik = STIK_MAP.get(vtype, "9")
    clean_stem = format_target_stem(meta, parsed)
    item_title = (meta["episode_title"] if (vtype == "tv" and meta.get("episode_title"))
                  else meta["title"])

    if args.dry_run:
        print(f"  [DRY RUN] Would tag type={vtype} (stik={stik}), title={item_title!r}"
              + (f", poster={meta['poster_url']}" if meta.get("poster_url") else "")
              + (f", rename -> {clean_stem}{video.suffix}" if args.rename else ""))
        return True

    # Download or load poster
    temp_poster = None
    poster_path = pathlib.Path(args.poster).expanduser().resolve() if args.poster else None
    if poster_path and not poster_path.is_file():
        print(f"  ERROR: poster not found: {poster_path}", file=sys.stderr)
        return False

    if not poster_path and meta.get("poster_url"):
        try:
            pdata, pext = download_bytes(meta["poster_url"])
            fd, tname = tempfile.mkstemp(suffix=pext)
            os.close(fd)
            temp_poster = pathlib.Path(tname)
            temp_poster.write_bytes(pdata)
            poster_path = temp_poster
            print(f"  Downloaded poster ({len(pdata)//1024} KB) from {meta['source']}")
        except Exception as e:
            print(f"  Warning: poster download failed ({e}); continuing without poster.")

    try:
        # Target filename (if --rename requested)
        target_video = video
        if args.rename and clean_stem:
            candidate = video.with_name(f"{clean_stem}{video.suffix}")
            if candidate != video:
                if candidate.exists():
                    print(f"  Warning: {candidate.name} already exists; keeping {video.name}")
                else:
                    if not ffmpeg_bin or args.sidecar or args.in_place:
                        os.rename(video, candidate)
                        target_video = candidate
                        print(f"  Renamed: {video.name} -> {candidate.name}")
                    else:
                        target_video = candidate

        # Sidecar-only mode (no ffmpeg needed, instant!)
        if not ffmpeg_bin or args.sidecar:
            if poster_path:
                dest = target_video.with_suffix(poster_path.suffix.lower())
                if poster_path.resolve() != dest.resolve():
                    shutil.copy2(poster_path, dest)
                print(f"  Saved sidecar poster: {dest.name}")
            if not ffmpeg_bin and not args.sidecar:
                print("  (ffmpeg not found — saved sidecar poster only; NAS picks it up after Re-index)")
            return True

        # Zero-reencode embed via ffmpeg (-c copy -movflags +faststart)
        fd, out_tmp = tempfile.mkstemp(suffix=video.suffix.lower(), dir=str(video.parent))
        os.close(fd)
        out_tmp_path = pathlib.Path(out_tmp)

        src_for_ffmpeg = target_video if target_video.exists() else video
        cmd = [ffmpeg_bin, "-y", "-i", str(src_for_ffmpeg)]
        if poster_path:
            cmd += ["-i", str(poster_path), "-map", "0:v:0", "-map", "0:a?", "-map", "0:s?", "-map", "1:0"]
        else:
            cmd += ["-map", "0"]

        cmd += ["-c", "copy"]
        if poster_path:
            cmd += ["-disposition:v:1", "attached_pic"]

        cmd += ["-metadata", f"title={item_title}", "-metadata", f"media_type={stik}"]
        if meta.get("year"):
            cmd += ["-metadata", f"date={meta['year']}"]
        if meta.get("genre"):
            cmd += ["-metadata", f"genre={meta['genre']}"]
        if meta.get("summary"):
            cmd += ["-metadata", f"description={meta['summary'][:250]}"]
        if vtype == "tv":
            cmd += ["-metadata", f"show={meta['title']}"]
            if parsed.get("season") is not None:
                cmd += ["-metadata", f"season_number={parsed['season']}"]
            if parsed.get("episode") is not None:
                cmd += ["-metadata", f"episode_sort={parsed['episode']}"]

        cmd += ["-movflags", "+faststart", str(out_tmp_path)]
        res = subprocess.run(cmd, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, text=True)
        if res.returncode != 0:
            out_tmp_path.unlink(missing_ok=True)
            print(f"  ERROR: ffmpeg failed:\n{res.stderr[-500:]}", file=sys.stderr)
            return False

        if args.in_place:
            os.replace(out_tmp_path, target_video)
            print(f"  Updated in place: {target_video.name}")
        else:
            final_out = (target_video if (args.rename and target_video != video)
                         else video.with_name(f"{clean_stem or video.stem}.tagged{video.suffix}"))
            os.replace(out_tmp_path, final_out)
            print(f"  Wrote: {final_out.name}")
        return True
    finally:
        if temp_poster:
            temp_poster.unlink(missing_ok=True)


def main() -> int:
    ap = argparse.ArgumentParser(
        description="Fetch online poster & metadata (TVmaze / IMDb / optional TMDB) and apply to MP4/M4V/MOV."
    )
    ap.add_argument("targets", nargs="+", help="Video file(s) or folder(s)")
    ap.add_argument("--type", choices=["movie", "tv", "mv", "home"],
                    help="Override auto-detected category")
    ap.add_argument("--query", help="Override search title")
    ap.add_argument("--year", type=int, help="Override release year")
    ap.add_argument("--title", help="Override output title")
    ap.add_argument("--show", help="Override TV show name")
    ap.add_argument("--season", type=int, help="Override season number")
    ap.add_argument("--episode", type=int, help="Override episode number")
    ap.add_argument("--poster", help="Use a local JPEG/PNG poster instead of downloading")
    ap.add_argument("--tmdb-key", default=os.environ.get("TMDB_API_KEY", ""),
                    help="Optional TMDB v3 API key (or set TMDB_API_KEY env var)")
    ap.add_argument("--offline", action="store_true", help="Skip online lookup")
    ap.add_argument("--sidecar", action="store_true",
                    help="Only save sidecar <video>.jpg/.png (instant, no remuxing)")
    ap.add_argument("--rename", action="store_true",
                    help="Rename file to clean official title (e.g. 'Title (2026).mp4')")
    ap.add_argument("--in-place", action="store_true", help="Replace original file atomically")
    ap.add_argument("--yes", "-y", action="store_true", help="Auto-pick top online match")
    ap.add_argument("--dry-run", action="store_true", help="Preview lookup & rename without modifying files")
    args = ap.parse_args()

    ffmpeg_bin = shutil.which("ffmpeg")
    if not ffmpeg_bin and not args.sidecar and not args.dry_run:
        print("Note: ffmpeg not found on PATH; will save sidecar posters (<video>.jpg) instead.")

    files = []
    for t in args.targets:
        p = pathlib.Path(t).expanduser()
        if p.is_dir():
            for child in sorted(p.rglob("*")):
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
    print(f"\nDone: {ok}/{len(files)} processed. Click Re-index on the NAS to refresh.")
    return 0 if ok == len(files) else 1


if __name__ == "__main__":
    raise SystemExit(main())
