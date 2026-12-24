/*
 * $Id: main.c 1445 2006-11-28 01:02:51Z rpedde $
 * Driver for multi-threaded daap server
 *
 * Copyright (C) 2003 Ron Pedde (ron@pedde.com)
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, write to the Free Software
 * Foundation, Inc., 59 Temple Place, Suite 330, Boston, MA  02111-1307  USA
 */

/**
 * \file main.c
 *
 * Driver for mt-daapd, including the main() function.  This
 * is responsible for kicking off the initial mp3 scan, starting
 * up the signal handler, starting up the webserver, and waiting
 * around for external events to happen (like a request to rescan,
 * or a background rescan to take place.)
 *
 * It also contains the daap handling callback for the webserver.
 * This should almost certainly be somewhere else, and is in
 * desparate need of refactoring, but somehow continues to be in
 * this file.
 *
 * \todo Refactor daap_handler()
 */

/** \mainpage mt-daapd
 * \section about_section About
 *
 * This is mt-daapd, an attempt to create an iTunes server for
 * linux and other POSIXish systems.  Maybe even Windows with cygwin,
 * eventually.
 *
 * You might check these locations for more info:
 * - <a href="http://sf.net/projects/mt-daapd">Project page on SourceForge</a>
 * - <a href="http://mt-daapd.sf.net">Home page</a>
 *
 */

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <id3tag.h>
#include <limits.h>
#include <netinet/in.h>
#include <pthread.h>
#include <pwd.h>
#include <restart.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>

#include "configfile.h"
#include "db-memory.h"
#include "daap.h"
#include "daap-proto.h"
#include "err.h"
#include "title-card.h"
#include "mp3-scanner.h"
#include "webserver.h"
#include "playlist.h"
#include "dynamic-art.h"

#ifndef WITHOUT_MDNS
#include "rend.h"
#endif

/**
 * Where the default configfile is.  On the NSLU2 running unslung,
 * thats in /opt, not /etc. */
#ifndef DEFAULT_CONFIGFILE
#ifdef NSLU2
#define DEFAULT_CONFIGFILE "/opt/etc/mt-daapd/mt-daapd.conf"
#else
#define DEFAULT_CONFIGFILE "/etc/mt-daapd.conf"
#endif
#endif

/** Where to dump the pidfile */
#ifndef PIDFILE
#define PIDFILE "/var/run/mt-daapd.pid"
#endif

/** You say po-tay-to, I say po-tat-o */
#ifndef SIGCLD
# define SIGCLD SIGCHLD
#endif

/** Seconds to sleep before checking for a shutdown or reload */
#define MAIN_SLEEP_INTERVAL  2

/** Let's hope if you have no atoll, you only have 32 bit inodes... */
#if !HAVE_ATOLL
#  define atoll(a) atol(a)
#endif

/*
 * Globals
 */
CONFIG config; /**< Main configuration structure, as read from configfile */

/*
 * Forwards
 */
static int daemon_start(void);
static void write_pid_file(void);
static void usage(char *program);
static void *signal_handler(void *arg);
static int start_signal_handler(pthread_t *handler_tid);
static void daap_handler(WS_CONNINFO *pwsc);
static int daap_auth(char *username, char *password);
static void serve_item_artwork(WS_CONNINFO *pwsc, unsigned long int item_id);
static const char *audio_mime_type(const MP3FILE *pmp3) {
    const char *ext = pmp3 ? pmp3->type : NULL;
    if(!ext) return "application/octet-stream";
    if(!strcasecmp(ext, "m4v")) return "video/x-m4v";
    if(!strcasecmp(ext, "mov")) return "video/quicktime";
    if(!strcasecmp(ext, "mp4")) return pmp3->has_video ? "video/mp4" : "audio/mp4";
    if(!strcasecmp(ext, "mp3")) return "audio/mpeg";
    if(!strcasecmp(ext, "m4a") || !strcasecmp(ext, "m4p")) return "audio/mp4";
    if(!strcasecmp(ext, "aac")) return "audio/aac";
    if(!strcasecmp(ext, "wav")) return "audio/wav";
    if(!strcasecmp(ext, "ogg")) return "audio/ogg";
    if(!strcasecmp(ext, "flac")) return "audio/flac";
    return pmp3->has_video ? "video/mp4" : "audio/mpeg";
}

/*
 * Parse RFC 7233 single byte range:
 *   bytes=start-end
 *   bytes=start-
 *   bytes=-suffix
 * Returns:
 *   1 if valid range parsed into *start_out..*end_out (inclusive)
 *   0 if Range header is absent or not a bytes= range
 *  -1 if Range is unsatisfiable (should return 416)
 */
static int parse_byte_range(const char *hdr, off_t total_len, off_t *start_out, off_t *end_out) {
    const char *p;
    char *endp;
    long long s, e;

    if(!hdr || strncasecmp(hdr, "bytes=", 6) != 0)
        return 0;

    if(total_len <= 0)
        return -1;

    p = hdr + 6;
    while(*p == ' ' || *p == '\t') p++;

    if(*p == '-') {
        /* suffix-byte-range-spec: -N */
        p++;
        e = strtoll(p, &endp, 10);
        if(endp == p || e <= 0)
            return -1;
        if((off_t)e >= total_len) {
            *start_out = 0;
        } else {
            *start_out = total_len - (off_t)e;
        }
        *end_out = total_len - 1;
        return 1;
    }

    s = strtoll(p, &endp, 10);
    if(endp == p || s < 0 || *endp != '-')
        return 0;

    if((off_t)s >= total_len)
        return -1;

    p = endp + 1;
    if(*p == '\0' || *p == ',' || *p == ' ' || *p == '\t') {
        *start_out = (off_t)s;
        *end_out = total_len - 1;
        return 1;
    }

    e = strtoll(p, &endp, 10);
    if(endp == p || e < s)
        return -1;

    if((off_t)e >= total_len)
        e = (long long)(total_len - 1);

    *start_out = (off_t)s;
    *end_out = (off_t)e;
    return 1;
}

static const char *detect_image_mime(const unsigned char *buf, size_t len) {
    if(len >= 8 &&
       buf[0] == 0x89 && buf[1] == 'P' && buf[2] == 'N' && buf[3] == 'G')
        return "image/png";
    if(len >= 3 && buf[0] == 0xFF && buf[1] == 0xD8 && buf[2] == 0xFF)
        return "image/jpeg";
    if(len >= 6 && !memcmp(buf, "GIF8", 4))
        return "image/gif";
    return "image/jpeg";
}

static unsigned char *extract_mp3_artwork(const char *path, size_t *out_len) {
    struct id3_file *id3f;
    struct id3_tag *tag;
    struct id3_frame *frame;
    unsigned char *res = NULL;
    int idx = 0;

    *out_len = 0;
    id3f = id3_file_open(path, ID3_FILE_MODE_READONLY);
    if(!id3f)
        return NULL;

    tag = id3_file_tag(id3f);
    if(tag) {
        while((frame = id3_tag_findframe(tag, "APIC", idx++)) != NULL) {
            if(frame->nfields >= 5) {
                id3_length_t blen = 0;
                id3_byte_t const *bdata = id3_field_getbinarydata(&frame->fields[4], &blen);
                if(bdata && blen > 16 && blen <= 8 * 1024 * 1024) {
                    res = (unsigned char *)malloc(blen);
                    if(res) {
                        memcpy(res, bdata, blen);
                        *out_len = (size_t)blen;
                    }
                    break;
                }
            }
        }
    }

    id3_file_close(id3f);
    return res;
}

static unsigned char *extract_aac_artwork(const char *path, size_t *out_len) {
    FILE *fp;
    unsigned int ilst_len = 0;
    off_t ilst_off;
    unsigned long cur_off = 0;
    unsigned char *res = NULL;

    *out_len = 0;
    fp = fopen(path, "rb");
    if(!fp)
        return NULL;

    ilst_off = aac_drilltoatom(fp, "moov:udta:meta:ilst", &ilst_len);
    if(ilst_off != -1 && ilst_len > 8) {
        while(cur_off + 8 < ilst_len) {
            unsigned int sz = 0;
            char atom[4];
            if(fread(&sz, 1, 4, fp) != 4 || fread(atom, 1, 4, fp) != 4)
                break;
            sz = ntohl(sz);
            if(sz < 8 || cur_off + sz > ilst_len)
                break;
            if(!memcmp(atom, "covr", 4) && sz > 24) {
                unsigned int dsz = 0;
                char datom[4];
                if(fread(&dsz, 1, 4, fp) == 4 && fread(datom, 1, 4, fp) == 4) {
                    dsz = ntohl(dsz);
                    if(!memcmp(datom, "data", 4) && dsz > 16 && dsz <= 8 * 1024 * 1024) {
                        size_t img_len = dsz - 16;
                        if(fseek(fp, 8, SEEK_CUR) == 0) {
                            res = (unsigned char *)malloc(img_len);
                            if(res) {
                                if(fread(res, 1, img_len, fp) == img_len) {
                                    *out_len = img_len;
                                } else {
                                    free(res);
                                    res = NULL;
                                }
                            }
                        }
                    }
                }
                break;
            }
            if(fseek(fp, (long)(sz - 8), SEEK_CUR) != 0)
                break;
            cur_off += sz;
        }
    }

    fclose(fp);
    return res;
}

static unsigned char *read_artwork_file(const char *path, size_t *out_len) {
    struct stat st;
    FILE *fp;
    unsigned char *buf;

    if(stat(path, &st) != 0 || !S_ISREG(st.st_mode) ||
       st.st_size <= 16 || st.st_size > 8 * 1024 * 1024)
        return NULL;

    fp = fopen(path, "rb");
    if(!fp)
        return NULL;

    buf = (unsigned char *)malloc((size_t)st.st_size);
    if(buf && fread(buf, 1, (size_t)st.st_size, fp) == (size_t)st.st_size) {
        fclose(fp);
        *out_len = (size_t)st.st_size;
        return buf;
    }
    if(buf) free(buf);
    fclose(fp);
    return NULL;
}

static unsigned char *extract_folder_artwork(const char *song_path, size_t *out_len) {
    static const char *sidecar_exts[] = { ".jpg", ".jpeg", ".png", ".JPG", ".PNG", NULL };
    static const char *names[] = {
        "cover.jpg", "folder.jpg", "Cover.jpg", "Folder.jpg",
        "front.jpg", "album.jpg", "cover.png", "folder.png", NULL
    };
    char base[PATH_MAX];
    char dir[PATH_MAX];
    char candidate[PATH_MAX];
    char *slash;
    char *dot;
    int i;
    unsigned char *buf;

    *out_len = 0;

    /* 1. Per-file sidecar poster next to the media file (e.g. Movie.jpg for Movie.mp4) */
    strncpy(base, song_path, sizeof(base) - 1);
    base[sizeof(base) - 1] = '\0';
    slash = strrchr(base, '/');
    dot = strrchr(base, '.');
    if(dot && (!slash || dot > slash)) {
        *dot = '\0';
        for(i = 0; sidecar_exts[i]; i++) {
            snprintf(candidate, sizeof(candidate), "%s%s", base, sidecar_exts[i]);
            buf = read_artwork_file(candidate, out_len);
            if(buf)
                return buf;
        }
    }

    /* 2. Folder-level cover image */
    strncpy(dir, song_path, sizeof(dir) - 1);
    dir[sizeof(dir) - 1] = '\0';
    slash = strrchr(dir, '/');
    if(!slash)
        return NULL;
    *slash = '\0';

    for(i = 0; names[i]; i++) {
        snprintf(candidate, sizeof(candidate), "%s/%s", dir, names[i]);
        buf = read_artwork_file(candidate, out_len);
        if(buf)
            return buf;
    }
    return NULL;
}

static void serve_item_artwork(WS_CONNINFO *pwsc, unsigned long int item_id) {
    MP3FILE *pmp3;
    unsigned char *img = NULL;
    size_t img_len = 0;
    int is_video = 0;
    int media_kind = 0;
    int song_length = 0;
    int is_hd = 0;
    unsigned int video_codec = 0;
    char title_buf[256];

    title_buf[0] = '\0';
    pmp3 = db_find(item_id);
    if(!pmp3) {
        ws_returnerror(pwsc, 204, "No Content");
        return;
    }

    is_video = pmp3->has_video;
    media_kind = pmp3->media_kind;
    song_length = pmp3->song_length;
    is_hd = pmp3->is_hd_video;
    video_codec = pmp3->video_codec;
    if(pmp3->title && *pmp3->title) {
        strncpy(title_buf, pmp3->title, sizeof(title_buf) - 1);
        title_buf[sizeof(title_buf) - 1] = '\0';
    } else if(pmp3->fname && *pmp3->fname) {
        strncpy(title_buf, pmp3->fname, sizeof(title_buf) - 1);
        title_buf[sizeof(title_buf) - 1] = '\0';
    }

    if(pmp3->path && pmp3->type) {
        if(!strcasecmp(pmp3->type, "mp3")) {
            img = extract_mp3_artwork(pmp3->path, &img_len);
        } else if(!strcasecmp(pmp3->type, "m4a") ||
                  !strcasecmp(pmp3->type, "m4p") ||
                  !strcasecmp(pmp3->type, "m4v") ||
                  !strcasecmp(pmp3->type, "mov") ||
                  !strcasecmp(pmp3->type, "mp4")) {
            img = extract_aac_artwork(pmp3->path, &img_len);
        }
        if(!img) {
            img = extract_folder_artwork(pmp3->path, &img_len);
        }
    }

    db_dispose(pmp3);
    free(pmp3);

    if(!img || img_len == 0) {
        if(img) free(img);
        if(is_video) {
            /* Generate a crisp 2:3 title card PNG so TV.app shows every video with title & badge */
            img = tc_generate_video_poster(title_buf, media_kind, song_length,
                                           is_hd, video_codec, &img_len);
            if(!img || img_len == 0) {
                if(img) free(img);
                ws_returnerror(pwsc, 204, "No Content");
                return;
            }
            ws_addresponseheader(pwsc, "Content-Type", "image/png");
            ws_addresponseheader(pwsc, "Content-Length", "%lu", (unsigned long)img_len);
            ws_addresponseheader(pwsc, "Cache-Control", "public, max-age=60");
            ws_writefd(pwsc, "HTTP/1.1 200 OK\r\n");
            ws_emitheaders(pwsc);
            if(pwsc->request_type != RT_HEAD) {
                r_write(pwsc->fd, img, img_len);
            }
            free(img);
            return;
        }
        ws_returnerror(pwsc, 204, "No Content");
        return;
    }

    ws_addresponseheader(pwsc, "Content-Type", "%s", detect_image_mime(img, img_len));
    ws_addresponseheader(pwsc, "Content-Length", "%lu", (unsigned long)img_len);
    ws_addresponseheader(pwsc, "Cache-Control", "public, max-age=3600");
    ws_writefd(pwsc, "HTTP/1.1 200 OK\r\n");
    ws_emitheaders(pwsc);

    if(pwsc->request_type != RT_HEAD) {
        r_write(pwsc->fd, img, img_len);
    }

    free(img);
}

/**
 * Handles authentication for the daap server.  This isn't the
 * authenticator for the web admin page, but rather the iTunes
 * authentication when trying to connect to the server.  Note that most
 * of this is actually handled in the web server registration, which
 * decides when to apply the authentication or not.  If you mess with
 * when and where the webserver applies auth or not, you'll likely
 * break something.  It seems that some requests must be authed, and others
 * not.  If you apply authentication somewhere that iTunes doesn't expect
 * it, it happily disconnects.
 *
 * \param username The username passed by iTunes
 * \param password The password passed by iTunes
 * \returns 1 if auth successful, 0 otherwise
 */
int daap_auth(char *username, char *password) {
    if((password == NULL) &&
       ((config.readpassword == NULL) || (strlen(config.readpassword)==0)))
        return 1;

    if(password == NULL)
        return 0;

    return !strcasecmp(password,config.readpassword);
}

#define GZCACHE_MAX_FILES 16
#define GZCACHE_MAX_BYTES (16 * 1024 * 1024)
#define GZCACHE_MAX_ENTRY_BYTES (8 * 1024 * 1024)

static pthread_mutex_t gzcache_mutex = PTHREAD_MUTEX_INITIALIZER;
static int gzcache_last_ver = -1;
static unsigned long gzcache_tmp_seq = 0;

static int gzcache_dir_path(char *out, size_t out_sz) {
    int n;
    if(!config.dbdir || !config.dbdir[0])
        return -1;
    n = snprintf(out, out_sz, "%s/gzcache", config.dbdir);
    return (n > 0 && (size_t)n < out_sz) ? 0 : -1;
}

/* Purge cache files: keep_ver <= 0 removes all .gz/.tmp entries; otherwise keeps v<keep_ver>-*.gz */
static void gzcache_purge_locked(const char *dir, int keep_ver) {
    DIR *dp = opendir(dir);
    struct dirent *de;
    char keep_prefix[32];
    size_t keep_len = 0;

    if(!dp)
        return;

    if(keep_ver > 0) {
        snprintf(keep_prefix, sizeof(keep_prefix), "v%d-", keep_ver);
        keep_len = strlen(keep_prefix);
    }

    while((de = readdir(dp)) != NULL) {
        const char *name = de->d_name;
        size_t len = strlen(name);
        int is_gz = (len > 3 && strcmp(name + len - 3, ".gz") == 0);
        int is_tmp = (strncmp(name, ".tmp-", 5) == 0);
        if(!is_gz && !is_tmp)
            continue;
        if(is_gz && keep_ver > 0 && strncmp(name, keep_prefix, keep_len) == 0)
            continue;
        {
            char path[PATH_MAX];
            if(snprintf(path, sizeof(path), "%s/%s", dir, name) < (int)sizeof(path))
                unlink(path);
        }
    }
    closedir(dp);
}

static void gzcache_purge(int keep_ver) {
    char dir[PATH_MAX];
    if(gzcache_dir_path(dir, sizeof(dir)) != 0)
        return;
    pthread_mutex_lock(&gzcache_mutex);
    gzcache_purge_locked(dir, keep_ver);
    gzcache_last_ver = keep_ver > 0 ? keep_ver : -1;
    pthread_mutex_unlock(&gzcache_mutex);
}

static void gzcache_evict_locked(const char *dir, size_t add_bytes) {
    typedef struct {
        char name[NAME_MAX + 1];
        time_t mtime;
        off_t size;
    } GZEntry;
    GZEntry entries[64];
    int count = 0;
    unsigned long long total = 0;
    DIR *dp = opendir(dir);
    struct dirent *de;

    if(!dp)
        return;

    while((de = readdir(dp)) != NULL && count < 64) {
        const char *name = de->d_name;
        size_t len = strlen(name);
        char path[PATH_MAX];
        struct stat st;
        if(!(len > 3 && strcmp(name + len - 3, ".gz") == 0))
            continue;
        if(snprintf(path, sizeof(path), "%s/%s", dir, name) >= (int)sizeof(path))
            continue;
        if(stat(path, &st) != 0 || !S_ISREG(st.st_mode))
            continue;
        strncpy(entries[count].name, name, NAME_MAX);
        entries[count].name[NAME_MAX] = '\0';
        entries[count].mtime = st.st_mtime;
        entries[count].size = st.st_size;
        total += (unsigned long long)st.st_size;
        count++;
    }
    closedir(dp);

    while(count > 0 && (count >= GZCACHE_MAX_FILES || (total + add_bytes) > (unsigned long long)GZCACHE_MAX_BYTES)) {
        int oldest = 0;
        int i;
        char path[PATH_MAX];
        for(i = 1; i < count; i++) {
            if(entries[i].mtime < entries[oldest].mtime)
                oldest = i;
        }
        if(snprintf(path, sizeof(path), "%s/%s", dir, entries[oldest].name) < (int)sizeof(path))
            unlink(path);
        total = (total >= (unsigned long long)entries[oldest].size)
            ? (total - (unsigned long long)entries[oldest].size) : 0;
        entries[oldest] = entries[count - 1];
        count--;
    }
}

static void fnv1a_update(unsigned long long *h, const void *buf, size_t len) {
    const unsigned char *p = (const unsigned char *)buf;
    size_t i;
    for(i = 0; i < len; i++) {
        *h ^= (unsigned long long)p[i];
        *h *= 1099511628211ULL;
    }
}

static void fnv1a_update_var(unsigned long long *h, WS_CONNINFO *pwsc, const char *name) {
    char *v = ws_getvar(pwsc, (char *)name);
    unsigned char present = v ? 1 : 0;
    fnv1a_update(h, name, strlen(name) + 1);
    fnv1a_update(h, &present, 1);
    if(v)
        fnv1a_update(h, v, strlen(v) + 1);
}

static int gzcache_is_cacheable_uri(const char *uri) {
    const char *p, *slash;
    if(!uri || strncmp(uri, "/databases/", 11) != 0)
        return 0;
    p = uri + 11;
    slash = strchr(p, '/');
    if(!slash || slash == p)
        return 0;
    p = slash + 1;
    if(strcasecmp(p, "items") == 0)
        return 1;
    if(strcasecmp(p, "containers") == 0)
        return 1;
    if(strcasecmp(p, "groups") == 0)
        return 1;
    if(strncasecmp(p, "browse/", 7) == 0)
        return 1;
    if(strncasecmp(p, "containers/", 11) == 0) {
        const char *q = strchr(p + 11, '/');
        if(q && strcasecmp(q + 1, "items") == 0)
            return 1;
    }
    return 0;
}

static int gzcache_client_wants_gzip(WS_CONNINFO *pwsc) {
    char *ae;
    if(!config.compress)
        return 0;
    ae = ws_getrequestheader(pwsc, "Accept-Encoding");
    return (ae && strcasestr(ae, "gzip") && !strcasestr(ae, "gzip;q=0")) ? 1 : 0;
}

static unsigned long long gzcache_key_hash(WS_CONNINFO *pwsc, int ver) {
    unsigned long long h = 14695981039346656037ULL;
    const unsigned char *u;
    fnv1a_update(&h, &ver, sizeof(ver));
    for(u = (const unsigned char *)pwsc->uri; u && *u; u++) {
        unsigned char c = (unsigned char)tolower(*u);
        fnv1a_update(&h, &c, 1);
    }
    fnv1a_update(&h, "", 1);
    fnv1a_update_var(&h, pwsc, "meta");
    fnv1a_update_var(&h, pwsc, "query");
    fnv1a_update_var(&h, pwsc, "index");
    fnv1a_update_var(&h, pwsc, "group-type");
    fnv1a_update_var(&h, pwsc, "filter");
    fnv1a_update_var(&h, pwsc, "type");
    fnv1a_update_var(&h, pwsc, "sort");
    return h;
}

static int gzcache_try_serve(WS_CONNINFO *pwsc, int ver, unsigned long long hash, int close_conn) {
    char dir[PATH_MAX], path[PATH_MAX];
    int fd;
    struct stat st;
    unsigned char magic[2];
    off_t sent;

    if(gzcache_dir_path(dir, sizeof(dir)) != 0)
        return 0;
    if(snprintf(path, sizeof(path), "%s/v%d-%016llx.gz", dir, ver, hash) >= (int)sizeof(path))
        return 0;

    pthread_mutex_lock(&gzcache_mutex);
    if(gzcache_last_ver != ver) {
        gzcache_purge_locked(dir, ver);
        gzcache_last_ver = ver;
    }
    fd = open(path, O_RDONLY);
    pthread_mutex_unlock(&gzcache_mutex);

    if(fd < 0)
        return 0;

    if(fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size < 18 ||
       pread(fd, magic, 2, 0) != 2 || magic[0] != 0x1f || magic[1] != 0x8b) {
        r_close(fd);
        unlink(path);
        return 0;
    }

    pwsc->close = close_conn;
    ws_addresponseheader(pwsc, "Content-Length", "%lld", (long long)st.st_size);
    ws_addresponseheader(pwsc, "Content-Encoding", "gzip");
    ws_writefd(pwsc, "HTTP/1.1 200 OK\r\n");
    ws_emitheaders(pwsc);

    if(pwsc->request_type != RT_HEAD) {
        sent = copyfile_len(fd, pwsc->fd, st.st_size);
        if(sent != st.st_size) {
            DPRINTF(E_INF, L_WS|L_DAAP, "gzcache short send for %s\n", pwsc->uri);
            pwsc->close = 1;
        }
    }
    r_close(fd);
    DPRINTF(E_DBG, L_WS|L_DAAP, "gzcache HIT %s (%lld bytes)\n", pwsc->uri, (long long)st.st_size);
    return 1;
}

static void gzcache_store(int ver, unsigned long long hash, const void *buf, size_t len) {
    char dir[PATH_MAX], tmp[PATH_MAX], final[PATH_MAX];
    int fd;
    unsigned long seq;
    const unsigned char *p = (const unsigned char *)buf;
    size_t rem = len;

    if(!config.compress || ver != db_version())
        return;
    if(len < 18 || len > GZCACHE_MAX_ENTRY_BYTES)
        return;
    if(p[0] != 0x1f || p[1] != 0x8b)
        return;
    if(gzcache_dir_path(dir, sizeof(dir)) != 0)
        return;

    pthread_mutex_lock(&gzcache_mutex);
    seq = ++gzcache_tmp_seq;
    if(mkdir(dir, 0755) != 0 && errno != EEXIST) {
        pthread_mutex_unlock(&gzcache_mutex);
        return;
    }
    if(gzcache_last_ver != ver) {
        gzcache_purge_locked(dir, ver);
        gzcache_last_ver = ver;
    }
    gzcache_evict_locked(dir, len);
    pthread_mutex_unlock(&gzcache_mutex);

    if(snprintf(tmp, sizeof(tmp), "%s/.tmp-%d-%lu-%016llx.gz", dir, (int)getpid(), seq, hash) >= (int)sizeof(tmp))
        return;
    if(snprintf(final, sizeof(final), "%s/v%d-%016llx.gz", dir, ver, hash) >= (int)sizeof(final))
        return;

    fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if(fd < 0)
        return;

    while(rem > 0) {
        ssize_t w = write(fd, p, rem);
        if(w <= 0) {
            if(w < 0 && errno == EINTR)
                continue;
            r_close(fd);
            unlink(tmp);
            return;
        }
        p += w;
        rem -= (size_t)w;
    }

    if(close(fd) != 0) {
        unlink(tmp);
        return;
    }

    pthread_mutex_lock(&gzcache_mutex);
    if(config.compress && ver == db_version()) {
        if(rename(tmp, final) != 0)
            unlink(tmp);
    } else {
        unlink(tmp);
    }
    pthread_mutex_unlock(&gzcache_mutex);
}

/**
 * This handles requests that are daap-related.  For example,
 * /server-info, /login, etc.  This should really be split up
 * into multiple functions, and perhaps moved into daap.c
 *
 * \param pwsc Webserver connection info, passed from the webserver
 *
 * \todo Decomplexify this!
 */
void daap_handler(WS_CONNINFO *pwsc) {
    int close;
    DAAP_BLOCK *root;
    int clientrev;

    /* for the /databases URI */
    char *uri;
    unsigned long int db_index;
    unsigned long int playlist_index;
    unsigned long int item=0;
    char *first, *last;
    char* index = 0;
    int streaming=0;
    int compress =0;
    int start_time;
    int end_time;
    int bytes_written;
    int gzcache_ver = 0;
    unsigned long long gzcache_hash = 0;
    int gzcache_ok = 0;

    MP3FILE *pmp3;
    int file_fd;
    int session_id=0;

    int img_fd;
    struct stat sb;
    long img_size;

    off_t offset=0;
    off_t real_len;
    off_t file_len;

    off_t bytes_copied=0;

    GZIP_STREAM *gz;

    close=pwsc->close;
    pwsc->close=1;  /* in case we have any errors */
    root=NULL;

    ws_addresponseheader(pwsc,"Accept-Ranges","bytes");
    ws_addresponseheader(pwsc,"DAAP-Server","mt-daapd/%s",VERSION);
    ws_addresponseheader(pwsc,"Content-Type","application/x-dmap-tagged");

    if(ws_getvar(pwsc,"session-id")) {
        session_id=atoi(ws_getvar(pwsc,"session-id"));
    }

    if(!strcasecmp(pwsc->uri,"/server-info")) {
        config_set_status(pwsc,session_id,"Sending server info");
        root=daap_response_server_info(config.servername,
                                       ws_getrequestheader(pwsc,"Client-DAAP-Version"));
    } else if (!strcasecmp(pwsc->uri,"/content-codes")) {
        config_set_status(pwsc,session_id,"Sending content codes");
        root=daap_response_content_codes();
    } else if (!strcasecmp(pwsc->uri,"/login")) {
        config_set_status(pwsc,session_id,"Logging in");
        root=daap_response_login(pwsc->hostname);
    } else if (!strcasecmp(pwsc->uri,"/update")) {
        int is_poll = 0;
        char *delta_str = ws_getvar(pwsc,"delta");
        char *rev_str = ws_getvar(pwsc,"revision-number");
        if(delta_str) {
            clientrev=atoi(delta_str);
            is_poll=1;
            config_set_status(pwsc,session_id,"Waiting for DB updates");
        } else if(rev_str && atoi(rev_str) >= db_version()) {
            /* iOS Home Sharing polls with revision-number=<cur> and no delta= */
            clientrev=db_version();
            is_poll=1;
            config_set_status(pwsc,session_id,"Waiting for DB updates");
        } else { /* first check */
            clientrev=db_version() - 1;
            config_set_status(pwsc,session_id,"Sending database");
        }
        root=daap_response_update(pwsc->fd,clientrev);
        if(is_poll && (root==NULL)) {
            DPRINTF(E_LOG,L_WS,"Client %s disconnected\n",pwsc->hostname);
            config_set_status(pwsc,session_id,NULL);
            pwsc->close=1;
            return;
        }
    } else if (!strcasecmp(pwsc->uri,"/logout")) {
        config_set_status(pwsc,session_id,NULL);
        ws_returnerror(pwsc,204,"Logout Successful");
        return;
    } else if(strcmp(pwsc->uri,"/databases")==0) {
        config_set_status(pwsc,session_id,"Sending database info");
        root=daap_response_dbinfo(config.servername);
        if(0 != (index = ws_getvar(pwsc, "index")))
            daap_handle_index(root, index);
    } else if(strncmp(pwsc->uri,"/databases/",11) == 0) {
        if(gzcache_is_cacheable_uri(pwsc->uri) && gzcache_client_wants_gzip(pwsc)) {
            gzcache_ver = db_version();
            gzcache_hash = gzcache_key_hash(pwsc, gzcache_ver);
            gzcache_ok = 1;
            if(gzcache_try_serve(pwsc, gzcache_ver, gzcache_hash, close)) {
                config_set_status(pwsc,session_id,NULL);
                return;
            }
        }

        /* the /databases/ uri will either be:
         *
         * /databases/id/items, which returns items in a db
         * /databases/id/containers, which returns a container
         * /databases/id/containers/id/items, which returns playlist elements
         * /databases/id/items/id.mp3, to spool an mp3
 * /databases/id/browse/category
         */

        uri = strdup(pwsc->uri);
        first=(char*)&uri[11];
        last=first;
        while((*last) && (*last != '/')) {
            last++;
        }

        if(*last) {
            *last='\0';
            db_index=atoll(first);

            last++;

            if(strncasecmp(last,"items/",6)==0) {
                /* either streaming /items/<id>.<ext> or artwork /items/<id>/extra_data/artwork */
                char *p = last + 6;
                char *slash = strchr(p, '/');
                if(slash && strstr(slash, "extra_data/artwork")) {
                    *slash = '\0';
                    item = atoll(p);
                    free(uri);
                    pwsc->close = close;
                    serve_item_artwork(pwsc, item);
                    return;
                }
                first = p;
                last = p;
                while((*last) && (*last != '.'))
                    last++;

                if(*last == '.') {
                    *last='\0';
                    item=atoll(first);
                    streaming=1;
                    DPRINTF(E_DBG,L_DAAP|L_WS,"Streaming request for id %lu\n",item);
                }
                free(uri);
            } else if (strncasecmp(last,"groups/",7)==0 && strstr(last, "extra_data/artwork")) {
                char *p = last + 7;
                char *slash = strchr(p, '/');
                unsigned long long group_id = 0;
                unsigned long int matched_id = 0;
                ENUMHANDLE henum;
                MP3FILE *cur;
                if(slash) *slash = '\0';
                group_id = strtoull(p, NULL, 10);
                free(uri);
                pwsc->close = close;
                if(group_id) {
                    henum = db_enum_begin();
                    while((cur = db_enum(&henum))) {
                        if(cur->album) {
                            unsigned long long aid = daap_album_id(cur->album);
                            if(aid == group_id || (aid & 0x7FFFFFFFULL) == group_id) {
                                matched_id = cur->id;
                                break;
                            }
                        }
                    }
                    db_enum_end(henum);
                    if(!matched_id)
                        matched_id = (unsigned long int)group_id;
                }
                if(matched_id) {
                    serve_item_artwork(pwsc, matched_id);
                } else {
                    ws_returnerror(pwsc, 204, "No Content");
                }
                return;
            } else if (strncasecmp(last,"items",5)==0) {
                /* songlist */
                free(uri);
                // pass the meta field request for processing
                // pass the query request for processing
                root=daap_response_songlist(ws_getvar(pwsc,"meta"),
                                            ws_getvar(pwsc,"query"));
                config_set_status(pwsc,session_id,"Sending songlist");
            } else if (strncasecmp(last,"containers/",11)==0) {
                /* playlist elements */
                first=last + 11;
                last=first;
                while((*last) && (*last != '/')) {
                    last++;
                }

                if(*last) {
                    *last='\0';
                    playlist_index=atoll(first);
                    // pass the meta list info for processing
                    root=daap_response_playlist_items(playlist_index,
                                                      ws_getvar(pwsc,"meta"),
                                                      ws_getvar(pwsc,"query"));
                }
                free(uri);
                config_set_status(pwsc,session_id,"Sending playlist info");
            } else if (strncasecmp(last,"groups",6)==0) {
                /* album/artist groups list for TV.app and iOS Music */
                free(uri);
                root = daap_response_groups(ws_getvar(pwsc,"group-type"),
                                            ws_getvar(pwsc,"meta"),
                                            ws_getvar(pwsc,"query"));
                config_set_status(pwsc,session_id,"Sending groups");
            } else if (strncasecmp(last,"containers",10)==0) {
                /* list of playlists */
                free(uri);
                root=daap_response_playlists(config.servername,
                                             ws_getvar(pwsc,"query"));
                config_set_status(pwsc,session_id,"Sending playlist info");
            } else if (strncasecmp(last,"browse/",7)==0) {
                config_set_status(pwsc,session_id,"Compiling browse info");
                root = daap_response_browse(last + 7,
                                            ws_getvar(pwsc, "filter"));
                config_set_status(pwsc,session_id,"Sending browse info");
                free(uri);
            }
        }

        // prune the full list if an index range was specified
        if(0 != (index = ws_getvar(pwsc, "index")))
            daap_handle_index(root, index);
    }

    if((!root)&&(!streaming)) {
        DPRINTF(E_DBG,L_WS|L_DAAP,"Bad request -- root=%x, streaming=%d\n",root,streaming);
        ws_returnerror(pwsc,400,"Invalid Request");
        config_set_status(pwsc,session_id,NULL);
        return;
    }

    pwsc->close=close;

    if(!streaming) {
        DPRINTF(E_DBG,L_WS,"Satisfying request\n");

        if(config.compress && root->reported_size >= 1000) {
          char *ae = ws_getrequestheader(pwsc,"Accept-Encoding");
          if(ae && strcasestr(ae,"gzip") && !strcasestr(ae,"gzip;q=0")) {
            compress=1;
          }
        }

        DPRINTF(E_DBG,L_WS|L_DAAP,"Serializing\n");
        start_time = time(NULL);
        if (compress) {
          DPRINTF(E_DBG,L_WS|L_DAAP,"Using compression: %s\n", pwsc->uri);
          gz = gzip_alloc();
          if (gz) {
            daap_serialize(root,pwsc->fd,gz);
            if (gzip_compress(gz) > 0) {
              bytes_written = gz->bytes_out;
              if (gzcache_ok) {
                gzcache_store(gzcache_ver, gzcache_hash, gz->out, (size_t)bytes_written);
              }
              ws_writefd(pwsc,"HTTP/1.1 200 OK\r\n");
              ws_addresponseheader(pwsc,"Content-Length","%d",bytes_written);
              ws_addresponseheader(pwsc,"Content-Encoding","gzip");
              DPRINTF(E_DBG,L_WS,"Emitting headers\n");
              ws_emitheaders(pwsc);
              if (gzip_close(gz,pwsc->fd) != bytes_written) {
                DPRINTF(E_LOG,L_WS|L_DAAP,"Error writing compressed data\n");
              }
              DPRINTF(E_DBG,L_WS|L_DAAP,"Compression ratio: %f\n",((double) bytes_written)/(8.0 + root->reported_size));
            } else {
              if (gz->in) free(gz->in);
              if (gz->out) free(gz->out);
              free(gz);
              gz = NULL;
              compress = 0;
            }
          } else {
            compress = 0;
          }
        }
        if (!compress) {
          bytes_written = root->reported_size + 8;
          ws_addresponseheader(pwsc,"Content-Length","%d",bytes_written);
          ws_writefd(pwsc,"HTTP/1.1 200 OK\r\n");
          DPRINTF(E_DBG,L_WS,"Emitting headers\n");
          ws_emitheaders(pwsc);
          daap_serialize(root,pwsc->fd,NULL);
        }
        end_time = time(NULL);
        DPRINTF(E_DBG,L_WS|L_DAAP,"Sent %d bytes in %d seconds\n",bytes_written,end_time-start_time);
        DPRINTF(E_DBG,L_WS|L_DAAP,"Done, freeing\n");
        daap_free(root);
    } else {
        /* stream out the song with RFC 7233 64-bit byte-range support */
        const char *range_hdr = ws_getrequestheader(pwsc, "range");
        off_t range_start = 0;
        off_t range_end = 0;
        int range_res = 0;
        off_t send_len = 0;

        pwsc->close=1;

        pmp3=db_find(item);
        if(!pmp3) {
            DPRINTF(E_LOG,L_DAAP|L_WS|L_DB,"Could not find requested item %lu\n",item);
            ws_returnerror(pwsc,404,"File Not Found");
        } else {
            /* got the file, let's open and serve it */
            file_fd=r_open2(pmp3->path,O_RDONLY);
            if(file_fd == -1) {
                pwsc->error=errno;
                DPRINTF(E_WARN,L_WS,"Thread %d: Error opening %s: %s\n",
                        pwsc->threadno,pmp3->path,strerror(errno));
                ws_returnerror(pwsc,404,"Not found");
                config_set_status(pwsc,session_id,NULL);
                db_dispose(pmp3);
                free(pmp3);
            } else {
                real_len=lseek(file_fd,0,SEEK_END);
                lseek(file_fd,0,SEEK_SET);

                if(real_len < 0) {
                    ws_returnerror(pwsc,500,"Internal Server Error");
                    r_close(file_fd);
                    db_dispose(pmp3);
                    free(pmp3);
                    return;
                }

                range_res = parse_byte_range(range_hdr, real_len, &range_start, &range_end);
                if(range_res < 0) {
                    ws_addresponseheader(pwsc,"Content-Range","bytes */%lld",(long long)real_len);
                    ws_returnerror(pwsc,416,"Range Not Satisfiable");
                    r_close(file_fd);
                    db_dispose(pmp3);
                    free(pmp3);
                    return;
                }

                if(range_res == 1) {
                    offset = range_start;
                    send_len = (range_end - range_start) + 1;
                } else {
                    offset = 0;
                    range_end = (real_len > 0) ? (real_len - 1) : 0;
                    send_len = real_len;
                }

                ws_addresponseheader(pwsc,"Content-Type","%s",audio_mime_type(pmp3));
                ws_addresponseheader(pwsc,"Content-Length","%lld",(long long)send_len);
                ws_addresponseheader(pwsc,"Connection","close");

                if(range_res == 1) {
                    ws_addresponseheader(pwsc,"Content-Range","bytes %lld-%lld/%lld",
                                         (long long)range_start,
                                         (long long)range_end,
                                         (long long)real_len);
                    ws_writefd(pwsc,"HTTP/1.1 206 Partial Content\r\n");
                } else {
                    ws_writefd(pwsc,"HTTP/1.1 200 OK\r\n");
                }

                ws_emitheaders(pwsc);

                if(pwsc->request_type != RT_HEAD && send_len > 0) {
                    config_set_status(pwsc,session_id,"Streaming file '%s'",pmp3->fname);
                    DPRINTF(E_LOG,L_WS,"Session %d: Streaming file '%s' to %s (range %lld-%lld/%lld)\n",
                            session_id,pmp3->fname,pwsc->hostname,
                            (long long)offset,(long long)range_end,(long long)real_len);

                    if(!offset)
                        config.stats.songs_served++;

                    if(offset > 0) {
                        lseek(file_fd,offset,SEEK_SET);
                    }

                    if((bytes_copied=copyfile_len(file_fd,pwsc->fd,send_len)) == -1) {
                        DPRINTF(E_INF,L_WS,"Error copying file to remote... %s\n",
                                strerror(errno));
                    } else {
                        DPRINTF(E_INF,L_WS,"Finished streaming file to remote: %lld bytes\n",
                                (long long)bytes_copied);
                    }
                }

                config_set_status(pwsc,session_id,NULL);
                r_close(file_fd);
                db_dispose(pmp3);
                free(pmp3);
            }
        }
    }

    DPRINTF(E_DBG,L_WS|L_DAAP,"Finished serving DAAP response\n");

    return;
}

/**
 * Fork and exit.  Stolen pretty much straight from Stevens.
 */
int daemon_start(void) {
    int childpid, fd;

    signal(SIGTTOU, SIG_IGN);
    signal(SIGTTIN, SIG_IGN);
    signal(SIGTSTP, SIG_IGN);
    signal(SIGPIPE, SIG_IGN);

    // Fork and exit
    if ((childpid = fork()) < 0) {
        fprintf(stderr, "Can't fork!\n");
        return -1;
    } else if (childpid > 0)
        exit(0);

#ifdef SETPGRP_VOID
    setpgrp();
#else
    setpgrp(0,0);
#endif

#ifdef TIOCNOTTY
    if ((fd = open("/dev/tty", O_RDWR)) >= 0) {
        ioctl(fd, TIOCNOTTY, (char *) NULL);
        close(fd);
    }
#endif

    if((fd = open("/dev/null", O_RDWR, 0)) != -1) {
        dup2(fd, STDIN_FILENO);
        dup2(fd, STDOUT_FILENO);
        dup2(fd, STDERR_FILENO);
        if (fd > 2)
            close(fd);
    }

    /*
    for (fd = 0; fd < FOPEN_MAX; fd++)
        close(fd);
    */

    errno = 0;

    chdir("/");
    umask(0);

    return 0;
}

/**
 * Print usage information to stdout
 *
 * \param program name of program (argv[0])
 */
void usage(char *program) {
    printf("Usage: %s [options]\n\n",program);
    printf("Options:\n");
    printf("  -d <number>    Debuglevel (0-9)\n");
    printf("  -D <mod,mod..> Debug modules\n");
    printf("  -m             Disable mDNS\n");
    printf("  -c <file>      Use configfile specified\n");
    printf("  -p             Parse playlist file\n");
    printf("  -f             Run in foreground\n");
    printf("  -y             Yes, go ahead and run as non-root user\n");
    printf("\n\n");
    printf("Valid debug modules:\n");
    printf(" config,webserver,database,scan,query,index,browse\n");
    printf(" playlist,art,daap,main,rend,misc\n");
    printf("\n\n");
}

/**
 * Drop privs.  This allows mt-daapd to run as a non-privileged user.
 * Hopefully this will limit the damage it could do if exploited
 * remotely.  Note that only the user need be specified.  GID
 * is set to the primary group of the user.
 *
 * \param user user to run as (or UID)
 */
int drop_privs(char *user) {
    int err;
    struct passwd *pw=NULL;

    /* drop privs */
    if(getuid() == (uid_t)0) {
        if(atoi(user)) {
            pw=getpwuid((uid_t)atoi(user)); /* doh! */
        } else {
            pw=getpwnam(config.runas);
        }

        if(pw) {
            if(initgroups(user,pw->pw_gid) != 0 ||
               setgid(pw->pw_gid) != 0 ||
               setuid(pw->pw_uid) != 0) {
                err=errno;
                fprintf(stderr,"Couldn't change to %s, gid=%d, uid=%d\n",
                        user,pw->pw_gid, pw->pw_uid);
                errno=err;
                return -1;
            }
        } else {
            err=errno;
            fprintf(stderr,"Couldn't lookup user %s\n",user);
            errno=err;
            return -1;
        }
    }

    return 0;
}

/**
 * Wait for signals and flag the main process.  This is
 * a thread handler for the signal processing thread.  It
 * does absolutely nothing except wait for signals.  The rest
 * of the threads are running with signals blocked, so this thread
 * is guaranteed to catch all the signals.  It sets flags in
 * the config structure that the main thread looks for.  Specifically,
 * the stop flag (from an INT signal), and the reload flag (from HUP).
 * \param arg NULL, but required of a thread procedure
 */
void *signal_handler(void *arg) {
    sigset_t intmask;
    int sig;
    int status;

    config.stop=0;
    config.reload=0;
    config.pid=getpid();

    DPRINTF(E_WARN,L_MAIN,"Signal handler started\n");

    while(!config.stop) {
        if((sigemptyset(&intmask) == -1) ||
           (sigaddset(&intmask, SIGCLD) == -1) ||
           (sigaddset(&intmask, SIGINT) == -1) ||
           (sigaddset(&intmask, SIGTERM) == -1) ||
           (sigaddset(&intmask, SIGHUP) == -1) ||
           (sigwait(&intmask, &sig) == -1)) {
            DPRINTF(E_FATAL,L_MAIN,"Error waiting for signals.  Aborting\n");
        } else {
            /* process the signal */
            switch(sig) {
            case SIGCLD:
                DPRINTF(E_LOG,L_MAIN,"Got CLD signal.  Reaping\n");
                while (waitpid(-1, &status, WNOHANG) > 0) {
                };
                break;
            case SIGINT:
            case SIGTERM:
                DPRINTF(E_LOG,L_MAIN,"Got INT/TERM signal. Notifying daap server.\n");
                config.stop=1;
                return NULL;
                break;
            case SIGHUP:
                DPRINTF(E_LOG,L_MAIN,"Got HUP signal. Notifying daap server.\n");
                config.reload=1;
                break;
            default:
                DPRINTF(E_LOG,L_MAIN,"What am I doing here?\n");
                break;
            }
        }
    }

    return NULL;
}

/**
 * Block signals, then start the signal handler.  The
 * signal handler started by spawning a new thread on
 * signal_handler().
 *
 * \returns 0 on success, -1 on failure with errno set
 */
int start_signal_handler(pthread_t *handler_tid) {
    int error;
    sigset_t set;

    if((sigemptyset(&set) == -1) ||
       (sigaddset(&set,SIGINT) == -1) ||
       (sigaddset(&set,SIGTERM) == -1) ||
       (sigaddset(&set,SIGHUP) == -1) ||
       (sigaddset(&set,SIGCLD) == -1) ||
       (sigprocmask(SIG_BLOCK, &set, NULL) == -1)) {
        DPRINTF(E_LOG,L_MAIN,"Error setting signal set\n");
        return -1;
    }

    if(error=pthread_create(handler_tid, NULL, signal_handler, NULL)) {
        errno=error;
        DPRINTF(E_LOG,L_MAIN,"Error creating signal_handler thread\n");
        return -1;
    }

    /* we'll not detach this... let's join it */
    //pthread_detach(handler_tid);
    return 0;
}

/**
 * Kick off the daap server and wait for events.
 *
 * This starts the initial db scan, sets up the signal
 * handling, starts the webserver, then sits back and waits
 * for events, as notified by the signal handler and the
 * web interface.  These events are communicated via flags
 * in the config structure.
 *
 * \param argc count of command line arguments
 * \param argv command line argument pointers
 * \returns 0 on success, -1 otherwise
 *
 * \todo split out a ws_init and ws_start, so that the
 * web space handlers can be registered before the webserver
 * starts.
 *
 */
int main(int argc, char *argv[]) {
    int option;
    char *configfile=DEFAULT_CONFIGFILE;
    WSCONFIG ws_config;
    WSHANDLE server;
    int parseonly=0;
    int foreground=0;
    int reload=0;
    int start_time;
    int end_time;
    int rescan_counter=0;
    int old_song_count;
    int force_non_root=0;
    pthread_t signal_tid;

    int pid_fd;
    FILE *pid_fp=NULL;

    config.use_mdns=1;
    err_debuglevel=1;

    while((option=getopt(argc,argv,"D:d:c:mpfry")) != -1) {
        switch(option) {
        case 'd':
            err_debuglevel=atoi(optarg);
            break;
        case 'D':
            if(err_setdebugmask(optarg)) {
                usage(argv[0]);
                exit(EXIT_FAILURE);
            }
            break;
        case 'f':
            foreground=1;
            break;

        case 'c':
            configfile=optarg;
            break;

        case 'm':
            config.use_mdns=0;
            break;

        case 'p':
            parseonly=1;
            foreground=1;
            break;

        case 'r':
            reload=1;
            break;

        case 'y':
            force_non_root=1;
            break;

        default:
            usage(argv[0]);
            exit(EXIT_FAILURE);
            break;
        }
    }

    if((getuid()) && (!force_non_root)) {
        fprintf(stderr,"You are not root.  This is almost certainly wrong.  If you are\n"
                "sure you want to do this, use the -y command-line switch\n");
        exit(EXIT_FAILURE);
    }

    /* read the configfile, if specified, otherwise
     * try defaults */
    config.stats.start_time=start_time=time(NULL);

    if(config_read(configfile)) {
        fprintf(stderr,"Error reading config file (%s)\n",configfile);
        exit(EXIT_FAILURE);
    }

    if(!foreground) {
        if(config.logfile) {
            err_setdest(config.logfile,LOGDEST_LOGFILE);
        } else {
            err_setdest("mt-daapd",LOGDEST_SYSLOG);
        }
    }

#ifndef WITHOUT_MDNS
    if((config.use_mdns) && (!parseonly)) {
        DPRINTF(E_LOG,L_MAIN,"Starting rendezvous daemon\n");
        if(rend_init(config.runas)) {
            DPRINTF(E_FATAL,L_MAIN|L_REND,"Error in rend_init: %s\n",strerror(errno));
        }
    }
#endif

    /* open the pidfile, so it can be written once we detach */
    if((!foreground) && (!force_non_root)) {
        if(-1 == (pid_fd = open(PIDFILE,O_CREAT | O_WRONLY | O_TRUNC, 0644)))
            DPRINTF(E_FATAL,L_MAIN,"Error opening pidfile (%s): %s\n",PIDFILE,strerror(errno));

        if(0 == (pid_fp = fdopen(pid_fd, "w")))
            DPRINTF(E_FATAL,L_MAIN,"fdopen: %s\n",strerror(errno));

        daemon_start();

        /* just to be on the safe side... */
        config.pid=0;
    }

    /* DWB: shouldn't this be done after dropping privs? */
    if(db_open(config.dbdir, reload))
        DPRINTF(E_FATAL,L_MAIN|L_DB,"Error in db_open: %s\n",strerror(errno));


    // Drop privs here
    if(drop_privs(config.runas)) {
        DPRINTF(E_FATAL,L_MAIN,"Error in drop_privs: %s\n",strerror(errno));
    }

    /* block signals and set up the signal handling thread */
    DPRINTF(E_LOG,L_MAIN,"Starting signal handler\n");
    if(start_signal_handler(&signal_tid)) {
        DPRINTF(E_FATAL,L_MAIN,"Error starting signal handler %s\n",strerror(errno));
    }


    if(pid_fp) {
        /* wait to for config.pid to be set by the signal handler */
        while(!config.pid) {
            sleep(1);
        }

        fprintf(pid_fp,"%d\n",config.pid);
        fclose(pid_fp);
    }

    DPRINTF(E_LOG,L_MAIN|L_PL,"Loading playlists\n");

    if(config.playlist)
        pl_load(config.playlist);

    if(parseonly) {
        if(!pl_error) {
            fprintf(stderr,"Parsed successfully.\n");
            pl_dump();
        }
        exit(EXIT_SUCCESS);
    }

    /* Initialize the database before starting */
    DPRINTF(E_LOG,L_MAIN|L_DB,"Initializing database\n");
    if(db_init()) {
        DPRINTF(E_FATAL,L_MAIN|L_DB,"Error in db_init: %s\n",strerror(errno));
    }

    DPRINTF(E_LOG,L_MAIN|L_SCAN,"Starting mp3 scan\n");
    if(scan_init(config.mp3dir)) {
        DPRINTF(E_FATAL,L_MAIN|L_SCAN,"Error scanning MP3 files: %s\n",strerror(errno));
    }

    /* start up the web server */
    ws_config.web_root=config.web_root;
    ws_config.port=config.port;

    DPRINTF(E_LOG,L_MAIN|L_WS,"Starting web server from %s on port %d\n",
            config.web_root, config.port);

    server=ws_start(&ws_config);
    if(!server) {
        DPRINTF(E_FATAL,L_MAIN|L_WS,"Error staring web server: %s\n",strerror(errno));
    }

    ws_registerhandler(server, "^.*$",config_handler,config_auth,1);
    /* Bypass the Home Sharing setup iOS Music insists on before listing
     * the library; never challenge for admin credentials here. */
    ws_registerhandler(server, "^/fp-setup$",ws_homesharing_bypass,NULL,0);
    ws_registerhandler(server, "^/home-share-verify$",ws_homesharing_bypass,NULL,0);
    ws_registerhandler(server, "^/authorized-dsids-update$",ws_homesharing_bypass,NULL,0);
    ws_registerhandler(server, "^/get-authorized-account-token$",ws_homesharing_bypass,NULL,0);
    ws_registerhandler(server, "^/server-info$",daap_handler,NULL,0);
    ws_registerhandler(server, "^/content-codes$",daap_handler,NULL,0);
    ws_registerhandler(server,"^/login$",daap_handler,daap_auth,0);
    ws_registerhandler(server,"^/update$",daap_handler,daap_auth,0);
    ws_registerhandler(server,"^/databases$",daap_handler,daap_auth,0);
    ws_registerhandler(server,"^/logout$",daap_handler,NULL,0);
    ws_registerhandler(server,"^/databases/.*",daap_handler,NULL,0);

#ifndef WITHOUT_MDNS
    if(config.use_mdns) { /* register services */
        DPRINTF(E_LOG,L_MAIN|L_REND,"Registering rendezvous names\n");
        rend_register(config.servername,"_daap._tcp",config.port);
        rend_register(config.servername,"_http._tcp",config.port);
    }
#endif

    end_time=time(NULL);

    DPRINTF(E_LOG,L_MAIN,"Scanned %d songs in  %d seconds\n",db_get_song_count(),
            end_time-start_time);

    gzcache_purge(0);

    config.stop=0;

    while(!config.stop) {
        if((config.rescan_interval) && (rescan_counter > config.rescan_interval)) {
            if((config.always_scan) || (config_get_session_count())) {
                config.reload=1;
            } else {
                DPRINTF(E_DBG,L_MAIN|L_SCAN|L_DB,"Skipped bground scan... no users\n");
            }
            rescan_counter=0;
        }

        if(config.reload) {
            old_song_count = db_get_song_count();
            start_time=time(NULL);

            DPRINTF(E_LOG,L_MAIN|L_DB|L_SCAN,"Rescanning database\n");
            if(scan_init(config.mp3dir)) {
                DPRINTF(E_LOG,L_MAIN|L_DB|L_SCAN,"Error rescanning... exiting\n");
                config.stop=1;
            }
            config.reload=0;
            gzcache_purge(0);
            DPRINTF(E_INF,L_MAIN|L_DB|L_SCAN,"Scanned %d songs (was %d) in %d seconds\n",
                    db_get_song_count(),old_song_count,time(NULL)-start_time);
        }

        sleep(MAIN_SLEEP_INTERVAL);
        rescan_counter += MAIN_SLEEP_INTERVAL;
    }

    DPRINTF(E_LOG,L_MAIN,"Stopping gracefully\n");

#ifndef WITHOUT_MDNS
    if(config.use_mdns) {
        DPRINTF(E_LOG,L_MAIN|L_REND,"Stopping rendezvous daemon\n");
        rend_stop();
    }
#endif

    DPRINTF(E_LOG,L_MAIN,"Stopping signal handler\n");
    if(!pthread_kill(signal_tid,SIGINT)) {
        pthread_join(signal_tid,NULL);
    }

    /* Got to find a cleaner way to stop the web server.
     * Closing the fd of the socking accepting doesn't necessarily
     * cause the accept to fail on some libcs.
     *
    DPRINTF(E_LOG,L_MAIN|L_WS,"Stopping web server\n");
    ws_stop(server);
    */

    config_close();

    DPRINTF(E_LOG,L_MAIN|L_DB,"Closing database\n");
    db_deinit();

#ifdef DEBUG_MEMORY
    fprintf(stderr,"Leaked memory:\n");
    err_leakcheck();
#endif

    DPRINTF(E_LOG,L_MAIN,"Done!\n");

    err_setdest(NULL,LOGDEST_STDERR);

    return EXIT_SUCCESS;
}

