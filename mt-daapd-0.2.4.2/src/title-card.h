/*
 * title-card.h — Lightweight pure-C 2:3 poster PNG generator for mt-daapd.
 * Zero external deps beyond zlib (-lz), already linked statically.
 * Generates a crisp 300x450 dark-slate poster card with category badge,
 * wrapped title, duration, and HD/codec pill when a video has no artwork.
 */
#ifndef _TITLE_CARD_H_
#define _TITLE_CARD_H_

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <zlib.h>

#define TC_W 300
#define TC_H 450

/* Standard 5x7 uppercase/symbol bitmap font (LSB = top row? No: 7 rows, 5 bits MSB..LSB) */
static const unsigned char *tc_glyph(char c) {
    static const unsigned char g_space[7]  = {0x00,0x00,0x00,0x00,0x00,0x00,0x00};
    static const unsigned char g_A[7]      = {0x0E,0x11,0x11,0x1F,0x11,0x11,0x11};
    static const unsigned char g_B[7]      = {0x1E,0x11,0x11,0x1E,0x11,0x11,0x1E};
    static const unsigned char g_C[7]      = {0x0E,0x11,0x10,0x10,0x10,0x11,0x0E};
    static const unsigned char g_D[7]      = {0x1C,0x12,0x11,0x11,0x11,0x12,0x1C};
    static const unsigned char g_E[7]      = {0x1F,0x10,0x10,0x1E,0x10,0x10,0x1F};
    static const unsigned char g_F[7]      = {0x1F,0x10,0x10,0x1E,0x10,0x10,0x10};
    static const unsigned char g_G[7]      = {0x0E,0x11,0x10,0x17,0x11,0x11,0x0F};
    static const unsigned char g_H[7]      = {0x11,0x11,0x11,0x1F,0x11,0x11,0x11};
    static const unsigned char g_I[7]      = {0x0E,0x04,0x04,0x04,0x04,0x04,0x0E};
    static const unsigned char g_J[7]      = {0x07,0x02,0x02,0x02,0x12,0x12,0x0C};
    static const unsigned char g_K[7]      = {0x11,0x12,0x14,0x18,0x14,0x12,0x11};
    static const unsigned char g_L[7]      = {0x10,0x10,0x10,0x10,0x10,0x10,0x1F};
    static const unsigned char g_M[7]      = {0x11,0x1B,0x15,0x15,0x11,0x11,0x11};
    static const unsigned char g_N[7]      = {0x11,0x19,0x15,0x13,0x11,0x11,0x11};
    static const unsigned char g_O[7]      = {0x0E,0x11,0x11,0x11,0x11,0x11,0x0E};
    static const unsigned char g_P[7]      = {0x1E,0x11,0x11,0x1E,0x10,0x10,0x10};
    static const unsigned char g_Q[7]      = {0x0E,0x11,0x11,0x11,0x15,0x12,0x0D};
    static const unsigned char g_R[7]      = {0x1E,0x11,0x11,0x1E,0x14,0x12,0x11};
    static const unsigned char g_S[7]      = {0x0F,0x10,0x10,0x0E,0x01,0x01,0x1E};
    static const unsigned char g_T[7]      = {0x1F,0x04,0x04,0x04,0x04,0x04,0x04};
    static const unsigned char g_U[7]      = {0x11,0x11,0x11,0x11,0x11,0x11,0x0E};
    static const unsigned char g_V[7]      = {0x11,0x11,0x11,0x11,0x11,0x0A,0x04};
    static const unsigned char g_W[7]      = {0x11,0x11,0x11,0x15,0x15,0x1B,0x11};
    static const unsigned char g_X[7]      = {0x11,0x11,0x0A,0x04,0x0A,0x11,0x11};
    static const unsigned char g_Y[7]      = {0x11,0x11,0x0A,0x04,0x04,0x04,0x04};
    static const unsigned char g_Z[7]      = {0x1F,0x01,0x02,0x04,0x08,0x10,0x1F};
    static const unsigned char g_0[7]      = {0x0E,0x11,0x13,0x15,0x19,0x11,0x0E};
    static const unsigned char g_1[7]      = {0x04,0x0C,0x04,0x04,0x04,0x04,0x0E};
    static const unsigned char g_2[7]      = {0x0E,0x11,0x01,0x06,0x08,0x10,0x1F};
    static const unsigned char g_3[7]      = {0x1F,0x02,0x04,0x06,0x01,0x11,0x0E};
    static const unsigned char g_4[7]      = {0x02,0x06,0x0A,0x12,0x1F,0x02,0x02};
    static const unsigned char g_5[7]      = {0x1F,0x10,0x1E,0x01,0x01,0x11,0x0E};
    static const unsigned char g_6[7]      = {0x06,0x08,0x10,0x1E,0x11,0x11,0x0E};
    static const unsigned char g_7[7]      = {0x1F,0x01,0x02,0x04,0x08,0x08,0x08};
    static const unsigned char g_8[7]      = {0x0E,0x11,0x11,0x0E,0x11,0x11,0x0E};
    static const unsigned char g_9[7]      = {0x0E,0x11,0x11,0x0F,0x01,0x02,0x0C};
    static const unsigned char g_dash[7]   = {0x00,0x00,0x00,0x1F,0x00,0x00,0x00};
    static const unsigned char g_dot[7]    = {0x00,0x00,0x00,0x00,0x00,0x0C,0x0C};
    static const unsigned char g_colon[7]  = {0x00,0x0C,0x0C,0x00,0x0C,0x0C,0x00};
    static const unsigned char g_apos[7]   = {0x04,0x04,0x08,0x00,0x00,0x00,0x00};
    static const unsigned char g_lparen[7] = {0x02,0x04,0x08,0x08,0x08,0x04,0x02};
    static const unsigned char g_rparen[7] = {0x08,0x04,0x02,0x02,0x02,0x04,0x08};
    static const unsigned char g_amp[7]    = {0x0C,0x12,0x14,0x08,0x15,0x12,0x0D};
    static const unsigned char g_slash[7]  = {0x01,0x02,0x02,0x04,0x08,0x08,0x10};
    static const unsigned char g_plus[7]   = {0x00,0x04,0x04,0x1F,0x04,0x04,0x00};
    static const unsigned char g_excl[7]   = {0x04,0x04,0x04,0x04,0x04,0x00,0x04};
    static const unsigned char g_qmark[7]  = {0x0E,0x11,0x02,0x04,0x04,0x00,0x04};

    if(c >= 'a' && c <= 'z') c = (char)(c - 'a' + 'A');
    switch(c) {
    case 'A': return g_A; case 'B': return g_B; case 'C': return g_C;
    case 'D': return g_D; case 'E': return g_E; case 'F': return g_F;
    case 'G': return g_G; case 'H': return g_H; case 'I': return g_I;
    case 'J': return g_J; case 'K': return g_K; case 'L': return g_L;
    case 'M': return g_M; case 'N': return g_N; case 'O': return g_O;
    case 'P': return g_P; case 'Q': return g_Q; case 'R': return g_R;
    case 'S': return g_S; case 'T': return g_T; case 'U': return g_U;
    case 'V': return g_V; case 'W': return g_W; case 'X': return g_X;
    case 'Y': return g_Y; case 'Z': return g_Z;
    case '0': return g_0; case '1': return g_1; case '2': return g_2;
    case '3': return g_3; case '4': return g_4; case '5': return g_5;
    case '6': return g_6; case '7': return g_7; case '8': return g_8;
    case '9': return g_9;
    case '-': return g_dash; case '.': return g_dot; case ':': return g_colon;
    case '\'': return g_apos; case '(': return g_lparen; case ')': return g_rparen;
    case '&': return g_amp; case '/': return g_slash; case '+': return g_plus;
    case '!': return g_excl; case '?': return g_qmark;
    default: return g_space;
    }
}

static inline void tc_put_px(unsigned char *rgb, int x, int y,
                             unsigned char r, unsigned char g, unsigned char b) {
    if(x < 0 || x >= TC_W || y < 0 || y >= TC_H) return;
    unsigned char *p = rgb + ((size_t)y * TC_W + (size_t)x) * 3;
    p[0] = r; p[1] = g; p[2] = b;
}

static void tc_fill_rect(unsigned char *rgb, int x, int y, int w, int h,
                         unsigned char r, unsigned char g, unsigned char b) {
    int yy, xx;
    for(yy = y; yy < y + h; yy++) {
        if(yy < 0 || yy >= TC_H) continue;
        for(xx = x; xx < x + w; xx++) {
            tc_put_px(rgb, xx, yy, r, g, b);
        }
    }
}

static void tc_draw_char(unsigned char *rgb, int x, int y, char c, int scale,
                         unsigned char r, unsigned char g, unsigned char b) {
    const unsigned char *gl = tc_glyph(c);
    int row, col;
    for(row = 0; row < 7; row++) {
        unsigned char bits = gl[row];
        for(col = 0; col < 5; col++) {
            if(bits & (1u << (4 - col))) {
                tc_fill_rect(rgb, x + col * scale, y + row * scale,
                             scale, scale, r, g, b);
            }
        }
    }
}

static void tc_draw_str(unsigned char *rgb, int x, int y, const char *s, int scale,
                        unsigned char r, unsigned char g, unsigned char b) {
    int cx = x;
    int step = 6 * scale;
    while(*s) {
        tc_draw_char(rgb, cx, y, *s, scale, r, g, b);
        cx += step;
        s++;
    }
}

/* Convert UTF-8 title to clean ASCII uppercase display string, stripping video extension
 * and replacing '.' / '_' with spaces. */
static void tc_clean_title(const char *src, char *dst, size_t dst_sz) {
    size_t di = 0;
    const unsigned char *p = (const unsigned char *)src;
    if(!src || !dst_sz) {
        if(dst_sz) dst[0] = '\0';
        return;
    }
    while(*p && di + 1 < dst_sz) {
        unsigned char c = *p;
        if(c == '.' || c == '_') {
            if(di > 0 && dst[di - 1] != ' ')
                dst[di++] = ' ';
            p++;
        } else if(c == 0xC3 && p[1]) {
            unsigned char n = p[1];
            char out = ' ';
            if((n >= 0x80 && n <= 0x85) || (n >= 0xA0 && n <= 0xA5)) out = 'A';
            else if(n == 0x87 || n == 0xA7) out = 'C';
            else if((n >= 0x88 && n <= 0x8B) || (n >= 0xA8 && n <= 0xAB)) out = 'E';
            else if((n >= 0x8C && n <= 0x8F) || (n >= 0xAC && n <= 0xAF)) out = 'I';
            else if(n == 0x91 || n == 0xB1) out = 'N';
            else if((n >= 0x92 && n <= 0x96) || (n >= 0xB2 && n <= 0xB6) || n == 0x98 || n == 0xB8) out = 'O';
            else if((n >= 0x99 && n <= 0x9C) || (n >= 0xB9 && n <= 0xBC)) out = 'U';
            else if(n == 0x9D || n == 0xBD || n == 0xBF) out = 'Y';
            if(out != ' ' || (di > 0 && dst[di - 1] != ' '))
                dst[di++] = out;
            p += 2;
        } else if(c == 0xC4 && p[1]) {
            unsigned char n = p[1];
            char out = ' ';
            if(n == 0x9E || n == 0x9F) out = 'G';      /* Ğ ğ */
            else if(n == 0xB0 || n == 0xB1) out = 'I'; /* İ ı */
            if(out != ' ') dst[di++] = out;
            p += 2;
        } else if(c == 0xC5 && p[1]) {
            unsigned char n = p[1];
            char out = ' ';
            if(n == 0x9E || n == 0x9F) out = 'S';      /* Ş ş */
            if(out != ' ') dst[di++] = out;
            p += 2;
        } else if(c >= 0x20 && c < 0x7F) {
            if(c == ' ' && (di == 0 || dst[di - 1] == ' ')) {
                p++;
                continue;
            }
            dst[di++] = (char)c;
            p++;
        } else {
            p++;
        }
    }
    while(di > 0 && dst[di - 1] == ' ') di--;
    dst[di] = '\0';

    /* Strip trailing " mp4" / " m4v" / " mov" left after '.' -> ' ' */
    if(di > 4) {
        char *tail = dst + di - 4;
        if(!strcasecmp(tail, " mp4") || !strcasecmp(tail, " m4v") || !strcasecmp(tail, " mov"))
            *tail = '\0';
    }
}

static size_t tc_write_u32_be(unsigned char *out, uint32_t v) {
    out[0] = (unsigned char)((v >> 24) & 0xFF);
    out[1] = (unsigned char)((v >> 16) & 0xFF);
    out[2] = (unsigned char)((v >> 8) & 0xFF);
    out[3] = (unsigned char)(v & 0xFF);
    return 4;
}

static size_t tc_append_chunk(unsigned char *out, const char type[4],
                              const unsigned char *data, uint32_t len) {
    size_t pos = 0;
    uLong crc;
    pos += tc_write_u32_be(out + pos, len);
    memcpy(out + pos, type, 4);
    pos += 4;
    if(len && data) {
        memcpy(out + pos, data, len);
        pos += len;
    }
    crc = crc32(0L, Z_NULL, 0);
    crc = crc32(crc, (const Bytef *)type, 4);
    if(len && data)
        crc = crc32(crc, data, len);
    pos += tc_write_u32_be(out + pos, (uint32_t)crc);
    return pos;
}

static unsigned char *tc_generate_video_poster(const char *raw_title,
                                               int media_kind,
                                               int song_length_ms,
                                               int is_hd,
                                               unsigned int video_codec,
                                               size_t *out_len) {
    static const unsigned char k_sig[8] = {137, 80, 78, 71, 13, 10, 26, 10};
    unsigned char *rgb = NULL;
    unsigned char *scan = NULL;
    unsigned char *zbuf = NULL;
    unsigned char *png = NULL;
    uLong zlen;
    size_t scan_sz = (size_t)TC_H * (1 + (size_t)TC_W * 3);
    int y;
    unsigned char ar, ag, ab;
    const char *badge;
    char title[128];
    char line[32];
    int scale = 3;
    int max_chars = 14; /* 14 * 18 = 252 px inside 300 px card (24px margins) */
    int ty = 92;
    int lines = 0;
    const char *p;
    char meta[64];

    *out_len = 0;
    rgb = (unsigned char *)malloc((size_t)TC_W * TC_H * 3);
    if(!rgb) return NULL;

    /* Subtle dark vertical gradient background (#1f2430 -> #101319) */
    for(y = 0; y < TC_H; y++) {
        unsigned char r = (unsigned char)(31 - (y * 15) / TC_H);
        unsigned char g = (unsigned char)(36 - (y * 17) / TC_H);
        unsigned char b = (unsigned char)(48 - (y * 23) / TC_H);
        int x;
        for(x = 0; x < TC_W; x++)
            tc_put_px(rgb, x, y, r, g, b);
    }

    /* Subtle inset border */
    tc_fill_rect(rgb, 0, 0, TC_W, 2, 46, 53, 69);
    tc_fill_rect(rgb, 0, TC_H - 2, TC_W, 2, 46, 53, 69);
    tc_fill_rect(rgb, 0, 0, 2, TC_H, 46, 53, 69);
    tc_fill_rect(rgb, TC_W - 2, 0, 2, TC_H, 46, 53, 69);

    /* Category accent color + badge */
    if(media_kind == 64) {
        ar = 20; ag = 184; ab = 166; badge = "TV SHOW";
    } else if(media_kind == 32) {
        ar = 236; ag = 72; ab = 153; badge = "MUSIC VIDEO";
    } else if(media_kind == 1024) {
        ar = 245; ag = 158; ab = 11; badge = "HOME VIDEO";
    } else {
        ar = 59; ag = 130; ab = 246; badge = "MOVIE";
    }

    /* Top accent bar */
    tc_fill_rect(rgb, 0, 0, TC_W, 6, ar, ag, ab);
    /* Decorative filmstrip line */
    tc_fill_rect(rgb, 24, 58, TC_W - 48, 2, 52, 60, 76);
    tc_fill_rect(rgb, 24, 58, 42, 2, ar, ag, ab);

    /* Category badge */
    tc_draw_str(rgb, 24, 30, badge, 2, ar, ag, ab);

    /* Word-wrapped title */
    tc_clean_title(raw_title ? raw_title : "Video", title, sizeof(title));
    if(!title[0]) strcpy(title, "VIDEO");

    /* Use smaller scale for very long titles so more fits legibly */
    if(strlen(title) > 54) {
        scale = 2;
        max_chars = 21; /* 21 * 12 = 252 px */
    }

    p = title;
    while(*p && lines < 7) {
        int take = 0;
        int last_space = -1;
        int len = 0;
        while(*p == ' ') p++;
        if(!*p) break;
        while(p[len] && len < max_chars) {
            if(p[len] == ' ') last_space = len;
            len++;
        }
        if(p[len] == '\0' || p[len] == ' ') {
            take = len;
        } else if(last_space > 0) {
            take = last_space;
        } else {
            take = max_chars;
        }
        if(take >= (int)sizeof(line)) take = (int)sizeof(line) - 1;
        memcpy(line, p, (size_t)take);
        line[take] = '\0';
        /* Show ellipsis if truncating on last line */
        if(lines == 6 && p[take] != '\0' && take >= 3) {
            line[take - 3] = '.';
            line[take - 2] = '.';
            line[take - 1] = '.';
        }
        tc_draw_str(rgb, 24, ty, line, scale, 241, 245, 249);
        ty += (7 * scale) + (scale == 3 ? 12 : 9);
        lines++;
        p += take;
    }

    /* Bottom metadata bar (kept well above TV.app's bottom duration bar) */
    tc_fill_rect(rgb, 24, TC_H - 110, TC_W - 48, 1, 52, 60, 76);

    meta[0] = '\0';
    if(song_length_ms > 0) {
        int total_sec = song_length_ms / 1000;
        int hrs = total_sec / 3600;
        int mins = (total_sec % 3600) / 60;
        int secs = total_sec % 60;
        if(hrs > 0)
            snprintf(meta, sizeof(meta), "%dH %dM", hrs, mins);
        else
            snprintf(meta, sizeof(meta), "%dM %dS", mins, secs);
    }
    if(meta[0])
        tc_draw_str(rgb, 24, TC_H - 93, meta, 2, 148, 163, 184);

    /* Codec / HD pill on bottom right */
    {
        const char *tag = NULL;
        if(video_codec == 0x68766331U) tag = is_hd ? "HEVC HD" : "HEVC";
        else if(video_codec == 0x64766831U) tag = "DV";
        else if(is_hd) tag = "HD";
        else if(video_codec == 0x61766331U) tag = "H.264";
        if(tag) {
            int tw = (int)strlen(tag) * 12;
            int px = TC_W - 24 - tw - 14;
            int py = TC_H - 98;
            tc_fill_rect(rgb, px, py, tw + 14, 24, 38, 45, 58);
            tc_draw_str(rgb, px + 8, py + 5, tag, 2, ar, ag, ab);
        }
    }

    /* Build PNG scanlines (filter byte 0 per row) */
    scan = (unsigned char *)malloc(scan_sz);
    if(!scan) { free(rgb); return NULL; }
    for(y = 0; y < TC_H; y++) {
        unsigned char *dst = scan + (size_t)y * (1 + (size_t)TC_W * 3);
        dst[0] = 0;
        memcpy(dst + 1, rgb + (size_t)y * TC_W * 3, (size_t)TC_W * 3);
    }
    free(rgb);
    rgb = NULL;

    zlen = compressBound((uLong)scan_sz);
    zbuf = (unsigned char *)malloc((size_t)zlen);
    if(!zbuf) { free(scan); return NULL; }
    if(compress2(zbuf, &zlen, scan, (uLong)scan_sz, 6) != Z_OK) {
        free(scan); free(zbuf); return NULL;
    }
    free(scan);
    scan = NULL;

    png = (unsigned char *)malloc(8 + 25 + 12 + (size_t)zlen + 12);
    if(!png) { free(zbuf); return NULL; }

    {
        unsigned char ihdr[13];
        size_t pos = 0;
        memcpy(png + pos, k_sig, 8); pos += 8;
        tc_write_u32_be(ihdr + 0, TC_W);
        tc_write_u32_be(ihdr + 4, TC_H);
        ihdr[8] = 8; /* bit depth */
        ihdr[9] = 2; /* RGB */
        ihdr[10] = 0; ihdr[11] = 0; ihdr[12] = 0;
        pos += tc_append_chunk(png + pos, "IHDR", ihdr, 13);
        pos += tc_append_chunk(png + pos, "IDAT", zbuf, (uint32_t)zlen);
        pos += tc_append_chunk(png + pos, "IEND", NULL, 0);
        *out_len = pos;
    }
    free(zbuf);
    return png;
}

#endif /* _TITLE_CARD_H_ */
