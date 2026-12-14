/*
 * Modulo 9: YouTube HD 16:9 en Consola VGA (64x36 pixeles + Paleta DAC 16 Colores)
 *  - Reproduccion completa por ventanas de 6 s con precarga en la pasarela v4.2.
 *  - Proporcion exacta 16:9 (sin deformacion): 64x18 celdas usando medios bloques
 *    CP437 (0xDF) con 16 colores de fondo (parpadeo desactivado via puerto 0x3C0).
 *  - Paleta VGA DAC reprogramable por escena (puertos 0x3C8/0x3C9, 262,144 colores RGB)
 *    + modo Cine 16 Grises DAC + comparacion en vivo con VGA Clasica.
 *  - Controles: Espacio (Pausa), Izq/Der (+/-6s), RePag/AvPag (+/-30s), M (HD/ASCII),
 *    C (DAC/Grises/VGA), +/- (FPS), R (Reiniciar), ESC (Salir y restaurar paleta).
 */
#include <stdint.h>
#include "youtube.h"
#include "descargas.h"
#include "net.h"
#include "scholar.h"
#include "teclado.h"
#include "reloj.h"
#include "audit.h"

#define COLS       80
#define YT_W       64
#define YT_H       18
#define YT_X0      7     /* Marco 66x20 centrado: cols 7..72, video interno cols 8..71 */
#define YT_Y0      2     /* Filas 2..21, video interno filas 3..20 */
#define YT_MAX_RES 6
#define YT_BATCH   30    /* cuadros por tramo (2 s a 15 FPS) */
#define YT_RX_SZ   102400 /* ~2,4 KB por cuadro x 30 + cabecera */
#define YT_FPS_MAX 15    /* cuadros por segundo como máximo (PIT a 100 Hz: ~6,7 tics por cuadro) */

typedef struct {
    char id[20];
    char title[104];
    char channel[44];
    char duration[16];
    char views[28];
} yt_item_t;

extern void kprint(const char *s);
extern void kputc(char c);
extern void kset_color(uint8_t c);
extern void kprint_dec(uint32_t v);
extern void kclear(void);
extern void kvga_texto_en(int x, int y, uint8_t color, const char *s);
extern void kvga_dibujar_caja(int x0, int y0, int ancho, int alto, uint8_t fondo, uint8_t borde);
extern void kvga_barra_titulo(const char *t);
extern void kvga_limpiar_area(int y_ini, int y_fin, uint8_t color);
extern void kvga_put_cell(int x, int y, uint8_t ch, uint8_t color);
extern void kvga_cursor_visible(int vis);
extern void kvga_paleta_guardar(void);
extern void kvga_paleta_aplicar(const uint8_t rgb6[16][3]);
extern void kvga_paleta_restaurar(int restaurar_blink);
extern void kset_cursor(int x, int y);
extern const char *kernel_usuario_corto(void);

extern int     kernel_get_tema(void);
extern uint8_t kcol_fondo(void);
extern uint8_t kcol_barra(void);
extern uint8_t kcol_caja(void);
extern uint8_t kcol_borde(void);
extern uint8_t kcol_caja_tit(void);
extern uint8_t kcol_caja_ten(void);
extern uint8_t kcol_sel(void);
extern uint8_t kcol_acento(void);
extern uint8_t kcol_titulo(void);
extern uint8_t kcol_ok(void);
extern uint8_t kcol_aviso(void);
extern uint8_t kcol_tenue(void);
extern uint8_t kcol_dato(void);

static char      yt_rx_buf[YT_RX_SZ];
static yt_item_t yt_res[YT_MAX_RES];
static yt_item_t yt_tmp_res[YT_MAX_RES];
static int       yt_num_res = 0;
static int       yt_pagina  = 1;
static int       yt_hay_mas = 0;
static int       yt_tot_res = 0;
static char      yt_fuente[52] = "";
static char      yt_ult_q[80]  = "";

static uint8_t yt_top[YT_BATCH][YT_H][YT_W];
static uint8_t yt_bot[YT_BATCH][YT_H][YT_W];
static uint8_t yt_pal6[16][3];
static uint8_t yt_pal_gris[16][3];
static uint8_t yt_remap_cls[16];
static uint8_t yt_remap_gris[16];
static uint8_t yt_lum[16];
static int     yt_tiene_pal    = 0;
static char    yt_modo_str[38] = "";
static char    yt_sub_str[76]  = "";
static int     yt_fps          = 5;
static int     yt_dur_seg      = 0;
static int     yt_total_frames = 0;
static int     yt_lote_start   = 0;
static int     yt_lote_count   = 0;

static const uint8_t classic_vga_rgb6[16][3] = {
    {0,0,0},   {0,0,42},  {0,42,0},  {0,42,42},
    {42,0,0},  {42,0,42}, {42,21,0}, {42,42,42},
    {21,21,21},{21,21,63},{21,63,21},{21,63,63},
    {63,21,21},{63,21,63},{63,63,21},{63,63,63}
};

/* ==================== UTILIDADES ==================== */
static int y_slen(const char *s) { int n = 0; while (s[n]) n++; return n; }

static int y_igual(const char *a, const char *b) {
    while (*a && *a == *b) { a++; b++; }
    return *a == *b;
}

static int y_empieza(const char *s, const char *pre) {
    while (*pre) { if (*s++ != *pre++) return 0; }
    return 1;
}

static void y_scpy(char *d, const char *s, int max) {
    int i = 0;
    while (i < max - 1 && s && s[i]) { d[i] = s[i]; i++; }
    d[i] = '\0';
}

static void y_u32_str(uint32_t v, char *out) {
    char tmp[12];
    int n = 0;
    do { tmp[n++] = (char)('0' + (v % 10u)); v /= 10u; } while (v);
    for (int i = 0; i < n; i++) out[i] = tmp[n - 1 - i];
    out[n] = '\0';
}

static void y_mmss_str(int segs, char out[8]) {
    if (segs < 0) segs = 0;
    int m = segs / 60;
    int s = segs % 60;
    if (m > 99) m = 99;
    out[0] = (char)('0' + (m / 10));
    out[1] = (char)('0' + (m % 10));
    out[2] = ':';
    out[3] = (char)('0' + (s / 10));
    out[4] = (char)('0' + (s % 10));
    out[5] = '\0';
}

static int y_parse_int(const char *s, int len) {
    int v = 0;
    for (int i = 0; i < len && s[i] >= '0' && s[i] <= '9'; i++) {
        v = v * 10 + (s[i] - '0');
    }
    return v;
}

static uint8_t y_hex_nib(char c) {
    if (c >= '0' && c <= '9') return (uint8_t)(c - '0');
    if (c >= 'A' && c <= 'F') return (uint8_t)(10 + (c - 'A'));
    if (c >= 'a' && c <= 'f') return (uint8_t)(10 + (c - 'a'));
    return 0;
}

static uint8_t y_utf8_vga(uint8_t a, uint8_t b) {
    if (a == 0xC3) {
        switch (b) {
            case 0x81: return 0x9B; case 0x89: return 0x90; case 0x8D: return 0x9C;
            case 0x93: return 0x9D; case 0x9A: return 0x9E; case 0x91: return 0xA5;
            case 0x9C: return 0x9A; case 0xA1: return 0xA0; case 0xA9: return 0x82;
            case 0xAD: return 0xA1; case 0xB3: return 0xA2; case 0xBA: return 0xA3;
            case 0xB1: return 0xA4; case 0xBC: return 0x81;
        }
    } else if (a == 0xC2) {
        switch (b) {
            case 0xBF: return 0xA8; case 0xA1: return 0xAD;
            case 0xBA: return 0xA7; case 0xB0: return 0xF8;
        }
    }
    return '?';
}

static void y_copiar_utf8_vga(char *dst, int max_len, const char *src, int src_len) {
    int o = 0;
    for (int i = 0; i < src_len && o < max_len - 1; ) {
        uint8_t c = (uint8_t)src[i];
        if ((c == 0xC3 || c == 0xC2) && i + 1 < src_len && ((uint8_t)src[i + 1] & 0xC0) == 0x80) {
            dst[o++] = (char)y_utf8_vga(c, (uint8_t)src[i + 1]);
            i += 2;
        } else if (c >= 0x80) {
            i++;
            while (i < src_len && ((uint8_t)src[i] & 0xC0) == 0x80) i++;
            dst[o++] = ' ';
        } else if (c >= 32) {
            dst[o++] = (char)c;
            i++;
        } else {
            i++;
        }
    }
    dst[o] = '\0';
}

static void y_url_pct(char *out, int *pos, int max_len, uint8_t b) {
    static const char hx[] = "0123456789ABCDEF";
    if (*pos + 3 >= max_len) return;
    out[(*pos)++] = '%';
    out[(*pos)++] = hx[(b >> 4) & 0xF];
    out[(*pos)++] = hx[b & 0xF];
}

static void y_vga_a_url(const char *in, char *out, int max_len) {
    int p = 0;
    for (int i = 0; in[i] && p < max_len - 7; i++) {
        uint8_t c = (uint8_t)in[i];
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.') {
            out[p++] = (char)c;
        } else if (c == ' ') {
            out[p++] = '+';
        } else if (c < 0x80) {
            y_url_pct(out, &p, max_len, c);
        } else {
            uint8_t b1 = 0xC3, b2 = 0;
            switch (c) {
                case 0xA0: b2 = 0xA1; break; case 0x82: b2 = 0xA9; break;
                case 0xA1: b2 = 0xAD; break; case 0xA2: b2 = 0xB3; break;
                case 0xA3: b2 = 0xBA; break; case 0xA4: b2 = 0xB1; break;
                case 0x81: b2 = 0xBC; break; case 0x9B: b2 = 0x81; break;
                case 0x90: b2 = 0x89; break; case 0x9C: b2 = 0x8D; break;
                case 0x9D: b2 = 0x93; break; case 0x9E: b2 = 0x9A; break;
                case 0xA5: b2 = 0x91; break; case 0x9A: b2 = 0x9C; break;
                default: b1 = 0; break;
            }
            if (b1 && b2) {
                y_url_pct(out, &p, max_len, b1);
                y_url_pct(out, &p, max_len, b2);
            }
        }
    }
    out[p] = '\0';
}

static int y_hdr_chunked(const char *hdr, int hdr_len) {
    const char *pat = "chunked";
    for (int i = 0; i + 7 <= hdr_len; i++) {
        int ok = 1;
        for (int k = 0; k < 7; k++) {
            char c = hdr[i + k];
            if (c >= 'A' && c <= 'Z') c = (char)(c + 32);
            if (c != pat[k]) { ok = 0; break; }
        }
        if (ok) return 1;
    }
    return 0;
}

static int y_dechunk(char *buf, int len) {
    int r = 0, w = 0;
    while (r < len) {
        while (r < len && (buf[r] == '\r' || buf[r] == '\n')) r++;
        if (r >= len) break;
        int csize = 0, dig = 0;
        while (r < len) {
            char c = buf[r];
            int v = -1;
            if (c >= '0' && c <= '9') v = c - '0';
            else if (c >= 'a' && c <= 'f') v = 10 + (c - 'a');
            else if (c >= 'A' && c <= 'F') v = 10 + (c - 'A');
            else break;
            csize = (csize << 4) | v;
            dig++; r++;
        }
        if (dig == 0) break;
        while (r < len && buf[r] != '\n') r++;
        if (r < len) r++;
        if (csize == 0) break;
        for (int k = 0; k < csize && r < len; k++) buf[w++] = buf[r++];
    }
    return w;
}

static int y_saltar_http_hdr(char *raw, int *total_len) {
    int n = *total_len;
    int body = -1;
    for (int i = 0; i + 3 < n; i++) {
        if (raw[i] == '\r' && raw[i + 1] == '\n' &&
            raw[i + 2] == '\r' && raw[i + 3] == '\n') {
            body = i + 4;
            break;
        }
    }
    if (body < 0) return -1;
    if (y_hdr_chunked(raw, body)) {
        int nbl = y_dechunk(raw + body, n - body);
        *total_len = body + nbl;
    }
    return body;
}

static void y_barra_inf(const char *txt, int aviso) {
    uint8_t bg = kcol_barra();
    uint8_t fg = aviso ? (uint8_t)((bg & 0xF0) | 0x0E) : bg;
    if (kernel_get_tema() == 2 && aviso) fg = 0x2F;
    char vacio[81];
    for (int i = 0; i < COLS; i++) vacio[i] = ' ';
    vacio[COLS] = '\0';
    kvga_texto_en(0, 24, bg, vacio);
    kvga_texto_en(1, 24, fg, txt);
}

static void y_barra_inf_video(const char *txt, int invertido) {
    /* Solo colores 0 (negro) y 15 (blanco) para mantener legibilidad con cualquier paleta DAC */
    uint8_t col = invertido ? 0xF0 : 0x0F;
    char vacio[81];
    for (int i = 0; i < COLS; i++) vacio[i] = ' ';
    vacio[COLS] = '\0';
    kvga_texto_en(0, 24, col, vacio);
    kvga_texto_en(1, 24, col, txt);
}

static void y_texto_trunc(int x, int y, int ancho, uint8_t col, const char *txt) {
    char tmp[81];
    int n = y_slen(txt);
    if (ancho > 80) ancho = 80;
    if (n <= ancho) {
        kvga_texto_en(x, y, col, txt);
        return;
    }
    int k = 0;
    for (int i = 0; i < ancho - 3 && i < n; i++) tmp[k++] = txt[i];
    tmp[k++] = '.'; tmp[k++] = '.'; tmp[k++] = '.';
    tmp[k] = '\0';
    kvga_texto_en(x, y, col, tmp);
}

static int y_popup(const char *titulo, const char *etiqueta, char *buf, int max_len) {
    int len = y_slen(buf);
    int cur = len;
    const int x0 = 9, y0 = 9, ancho = 62, alto = 7;

    while (1) {
        kvga_dibujar_caja(x0, y0, ancho, alto, kcol_caja(), kcol_borde());
        kvga_texto_en(x0 + 3, y0 + 1, kcol_caja_tit(), titulo);
        kvga_texto_en(x0 + 3, y0 + 3, kcol_caja(), etiqueta);

        int fx = x0 + 3 + y_slen(etiqueta);
        int fw = (x0 + ancho - 3) - fx;
        if (fw > 42) fw = 42;
        char vacio[44];
        for (int i = 0; i < fw; i++) vacio[i] = ' ';
        vacio[fw] = '\0';
        kvga_texto_en(fx, y0 + 3, 0x0F, vacio);

        int vs = (cur >= fw) ? (cur - fw + 1) : 0;
        char vis[44];
        int vn = 0;
        for (int i = vs; i < len && vn < fw; i++) vis[vn++] = buf[i];
        vis[vn] = '\0';
        kvga_texto_en(fx, y0 + 3, 0x0F, vis);

        kvga_texto_en(x0 + 3, y0 + 5, kcol_caja_ten(), "Enter: buscar  |  Escribe 'demo' para pruebas  |  ESC: salir");
        kset_cursor(fx + (cur - vs), y0 + 3);

        int k = teclado_getkey();
        if (k == KEY_ESC) return 0;
        if (k == KEY_ENTER) { buf[len] = '\0'; return 1; }
        if (k == KEY_LEFT) { if (cur > 0) cur--; }
        else if (k == KEY_RIGHT) { if (cur < len) cur++; }
        else if (k == KEY_HOME) { cur = 0; }
        else if (k == KEY_END) { cur = len; }
        else if (k == KEY_BS) {
            if (cur > 0) {
                for (int i = cur; i <= len; i++) buf[i - 1] = buf[i];
                cur--; len--;
            }
        } else if (k == KEY_DEL) {
            if (cur < len) {
                for (int i = cur + 1; i <= len; i++) buf[i - 1] = buf[i];
                len--;
            }
        } else if (k == KEY_CTRL_V) {
            const char *cl = clip_obtener();
            int clen = clip_largo();
            for (int i = 0; i < clen && len < max_len - 1; i++) {
                uint8_t ch = (uint8_t)cl[i];
                if (ch < 32) continue;
                for (int j = len; j >= cur; j--) buf[j + 1] = buf[j];
                buf[cur++] = (char)ch; len++;
            }
        } else if (k >= 32 && k < 0x100 && len < max_len - 1) {
            for (int j = len; j >= cur; j--) buf[j + 1] = buf[j];
            buf[cur++] = (char)k; len++;
        }
    }
}

/* ==================== PALETAS DAC (ADAPTATIVA, GRISES Y CLASICA) ==================== */
static void yt_preparar_tablas_paleta(void) {
    /* Paleta de 16 tonos reales de gris para modo Cine B/N */
    for (int i = 0; i < 16; i++) {
        uint8_t g = (uint8_t)((i * 63) / 15);
        yt_pal_gris[i][0] = g;
        yt_pal_gris[i][1] = g;
        yt_pal_gris[i][2] = g;
    }

    for (int i = 0; i < 16; i++) {
        int r = yt_pal6[i][0];
        int g = yt_pal6[i][1];
        int b = yt_pal6[i][2];
        int lum = (r * 3 + g * 6 + b) / 10; /* 0..63 */
        yt_lum[i] = (uint8_t)lum;
        int gi = (lum * 15 + 31) / 63;
        if (gi > 15) gi = 15;
        yt_remap_gris[i] = (uint8_t)gi;

        /* Color mas cercano en la paleta VGA clasica de BIOS */
        int best = 0;
        int best_d = 999999;
        for (int j = 0; j < 16; j++) {
            int dr = r - classic_vga_rgb6[j][0];
            int dg = g - classic_vga_rgb6[j][1];
            int db = b - classic_vga_rgb6[j][2];
            int d = dr * dr * 2 + dg * dg * 3 + db * db;
            if (d < best_d) { best_d = d; best = j; }
        }
        yt_remap_cls[i] = (uint8_t)best;
    }
}

static void yt_parsear_paleta(const char *s, int len) {
    int idx = 0;
    int pos = 0;
    while (idx < 16 && pos + 5 < len) {
        while (pos < len && (s[pos] == ',' || s[pos] == ' ')) pos++;
        if (pos + 5 >= len) break;
        uint8_t r8 = (uint8_t)((y_hex_nib(s[pos])     << 4) | y_hex_nib(s[pos + 1]));
        uint8_t g8 = (uint8_t)((y_hex_nib(s[pos + 2]) << 4) | y_hex_nib(s[pos + 3]));
        uint8_t b8 = (uint8_t)((y_hex_nib(s[pos + 4]) << 4) | y_hex_nib(s[pos + 5]));
        yt_pal6[idx][0] = (uint8_t)(r8 >> 2);
        yt_pal6[idx][1] = (uint8_t)(g8 >> 2);
        yt_pal6[idx][2] = (uint8_t)(b8 >> 2);
        idx++;
        pos += 6;
    }
    if (idx == 16) {
        /* Garantizar 0=negro y 15=blanco para legibilidad del HUD */
        yt_pal6[0][0] = 0;  yt_pal6[0][1] = 0;  yt_pal6[0][2] = 0;
        yt_pal6[15][0] = 63; yt_pal6[15][1] = 63; yt_pal6[15][2] = 63;
        yt_tiene_pal = 1;
    } else {
        for (int i = 0; i < 16; i++) {
            yt_pal6[i][0] = classic_vga_rgb6[i][0];
            yt_pal6[i][1] = classic_vga_rgb6[i][1];
            yt_pal6[i][2] = classic_vga_rgb6[i][2];
        }
        yt_tiene_pal = 0;
    }
    yt_preparar_tablas_paleta();
}

static void yt_aplicar_modo_color(int color_mode) {
    if (color_mode == 0 && yt_tiene_pal) {
        kvga_paleta_aplicar(yt_pal6);
    } else if (color_mode == 1) {
        kvga_paleta_aplicar(yt_pal_gris);
    } else {
        kvga_paleta_restaurar(0); /* VGA clasica pero con 16 colores de fondo activos */
    }
}

/* ==================== BUSQUEDA YOUTUBE PAGINADA (/yt/search) ==================== */
static int yt_parsear_busqueda(char *raw, int total_len) {
    int body = y_saltar_http_hdr(raw, &total_len);
    if (body < 0) return -1;

    int tmp_num = 0;
    int tmp_more = -1;
    int tmp_tot = 0;
    char tmp_fuente[52];
    y_scpy(tmp_fuente, "YouTube", sizeof(tmp_fuente));
    int cur = -1;

    int i = body;
    while (i < total_len) {
        int j = i;
        while (j < total_len && raw[j] != '\n') j++;
        int llen = j - i;
        if (llen > 0 && raw[i + llen - 1] == '\r') llen--;
        const char *ln = raw + i;
        i = j + 1;

        if (llen == 3 && ln[0] == '-' && ln[1] == '-' && ln[2] == '-') {
            if (tmp_num < YT_MAX_RES) {
                cur = tmp_num++;
                yt_tmp_res[cur].id[0] = '\0';
                yt_tmp_res[cur].title[0] = '\0';
                yt_tmp_res[cur].channel[0] = '\0';
                yt_tmp_res[cur].duration[0] = '\0';
                yt_tmp_res[cur].views[0] = '\0';
            } else {
                cur = -1;
            }
        } else if (llen == 3 && ln[0] == 'E' && ln[1] == 'N' && ln[2] == 'D') {
            break;
        } else if (llen > 8 && y_empieza(ln, "SOURCE: ")) {
            y_copiar_utf8_vga(tmp_fuente, sizeof(tmp_fuente), ln + 8, llen - 8);
        } else if (cur < 0 && llen > 6 && y_empieza(ln, "MORE: ")) {
            tmp_more = (ln[6] == '1') ? 1 : 0;
        } else if (cur < 0 && llen > 7 && y_empieza(ln, "TOTAL: ")) {
            tmp_tot = y_parse_int(ln + 7, llen - 7);
        } else if (cur >= 0) {
            if (llen > 4 && y_empieza(ln, "ID: "))
                y_copiar_utf8_vga(yt_tmp_res[cur].id, sizeof(yt_tmp_res[cur].id), ln + 4, llen - 4);
            else if (llen > 7 && y_empieza(ln, "TITLE: "))
                y_copiar_utf8_vga(yt_tmp_res[cur].title, sizeof(yt_tmp_res[cur].title), ln + 7, llen - 7);
            else if (llen > 9 && y_empieza(ln, "CHANNEL: "))
                y_copiar_utf8_vga(yt_tmp_res[cur].channel, sizeof(yt_tmp_res[cur].channel), ln + 9, llen - 9);
            else if (llen > 10 && y_empieza(ln, "DURATION: "))
                y_copiar_utf8_vga(yt_tmp_res[cur].duration, sizeof(yt_tmp_res[cur].duration), ln + 10, llen - 10);
            else if (llen > 7 && y_empieza(ln, "VIEWS: "))
                y_copiar_utf8_vga(yt_tmp_res[cur].views, sizeof(yt_tmp_res[cur].views), ln + 7, llen - 7);
        }
    }

    while (tmp_num > 0 && yt_tmp_res[tmp_num - 1].id[0] == '\0') tmp_num--;
    if (tmp_num <= 0) return 0;

    for (int k = 0; k < tmp_num; k++) yt_res[k] = yt_tmp_res[k];
    yt_num_res = tmp_num;
    y_scpy(yt_fuente, tmp_fuente, sizeof(yt_fuente));
    yt_hay_mas = (tmp_more >= 0) ? tmp_more : 0;
    yt_tot_res = tmp_tot;
    return yt_num_res;
}

static int yt_ejecutar_busqueda(const char *query, int page, const char **err_out) {
    if (page < 1) page = 1;
    if (!net_tiene_ip()) {
        if (net_listo() && net_dhcp(1) == 0) scholar_init();
        else {
            if (err_out) *err_out = "Sin conexión a Internet. Revisa VirtualBox -> Red -> NAT.";
            return -1;
        }
    }

    char q_enc[200];
    y_vga_a_url(query, q_enc, sizeof(q_enc));
    char pstr[10];
    y_u32_str((uint32_t)page, pstr);

    char ruta[272];
    int p = 0;
    const char *pre = "/yt/search?q=";
    const char *suf = "&n=6&page=";
    for (int i = 0; pre[i]; i++) ruta[p++] = pre[i];
    for (int i = 0; q_enc[i] && p < 245; i++) ruta[p++] = q_enc[i];
    for (int i = 0; suf[i] && p < 260; i++) ruta[p++] = suf[i];
    for (int i = 0; pstr[i] && p < 271; i++) ruta[p++] = pstr[i];
    ruta[p] = '\0';

    int code = 0;
    int n = net_http_get_ex(scholar_gateway_host(), scholar_gateway_port(), ruta, yt_rx_buf, YT_RX_SZ, &code, 1);
    if (((n < 0 && n != -5) || (n > 0 && code != 200 && code != 404)) && scholar_respaldo_local() == 0) {
        /* Respaldo: la nube no respondió, probar con la pasarela del PC */
        n = net_http_get_ex(scholar_gateway_host(), scholar_gateway_port(), ruta, yt_rx_buf, YT_RX_SZ, &code, 1);
    }
    if (n == -5) { if (err_out) *err_out = "Búsqueda cancelada por el usuario."; return -5; }
    if (n < 0) {
        if (err_out) *err_out = scholar_gateway_en_nube()
            ? "No responde la pasarela en la nube (verifica Internet o el servidor)."
            : "La pasarela de tu PC está apagada. Ejecuta Instalar_ArgosOS.bat en Windows.";
        return -2;
    }
    if (code == 404) {
        if (err_out) *err_out = "Tu pasarela es antigua y no tiene YouTube. Actualízala.";
        return -3;
    }
    if (code != 200) {
        if (err_out) *err_out = "Error HTTP en la pasarela de YouTube.";
        return -3;
    }

    int c = yt_parsear_busqueda(yt_rx_buf, n);
    if (c <= 0) {
        if (err_out) *err_out = (page > 1) ? "No hay más videos en la siguiente página."
                                           : "No se encontraron videos para esa búsqueda.";
        return 0;
    }
    yt_pagina = page;
    y_scpy(yt_ult_q, query, sizeof(yt_ult_q));
    if (page == 1) audit_registrar(LOG_INFO, kernel_usuario_corto(), "YT_SEARCH", query);
    return c;
}

/* ==================== DESCARGA Y PARSEO DE LOTES HD (/yt/batch) ==================== */
static int yt_parsear_batch(char *raw, int total_len) {
    int body = y_saltar_http_hdr(raw, &total_len);
    if (body < 0) return -1;

    /* Guardar el estado del tramo actual por si la respuesta llega vacía */
    int old_count = yt_lote_count, old_fps = yt_fps, old_dur = yt_dur_seg;
    int old_total = yt_total_frames, old_start = yt_lote_start;
    yt_lote_count = 0;
    yt_fps = 5;
    yt_dur_seg = 0;
    yt_total_frames = 0;
    yt_tiene_pal = 0;
    y_scpy(yt_modo_str, "HD 16:9 (DAC)", sizeof(yt_modo_str));
    yt_sub_str[0] = '\0';

    int cur_f = -1;
    int cur_r = 0;
    int i = body;

    while (i < total_len) {
        int j = i;
        while (j < total_len && raw[j] != '\n') j++;
        int llen = j - i;
        if (llen > 0 && raw[i + llen - 1] == '\r') llen--;
        const char *ln = raw + i;
        i = j + 1;

        if (llen == 5 && y_empieza(ln, "FRAME")) {
            if (yt_lote_count < YT_BATCH) {
                cur_f = yt_lote_count++;
                cur_r = 0;
                for (int r = 0; r < YT_H; r++)
                    for (int c = 0; c < YT_W; c++) { yt_top[cur_f][r][c] = 0; yt_bot[cur_f][r][c] = 0; }
            } else {
                cur_f = -1;
            }
        } else if (llen == 3 && ln[0] == 'E' && ln[1] == 'N' && ln[2] == 'D') {
            break;
        } else if (cur_f >= 0 && cur_r < YT_H && llen >= YT_W * 2) {
            for (int c = 0; c < YT_W; c++) {
                yt_top[cur_f][cur_r][c] = y_hex_nib(ln[c * 2]);
                yt_bot[cur_f][cur_r][c] = y_hex_nib(ln[c * 2 + 1]);
            }
            cur_r++;
        } else if (cur_f < 0) {
            if (llen > 6 && y_empieza(ln, "MODE: "))
                y_copiar_utf8_vga(yt_modo_str, sizeof(yt_modo_str), ln + 6, llen - 6);
            else if (llen > 5 && y_empieza(ln, "FPS: ")) {
                int fv = y_parse_int(ln + 5, llen - 5);
                if (fv >= 1 && fv <= YT_FPS_MAX) yt_fps = fv;
            } else if (llen > 5 && y_empieza(ln, "DUR: ")) {
                yt_dur_seg = y_parse_int(ln + 5, llen - 5);
            } else if (llen > 7 && y_empieza(ln, "TOTAL: ")) {
                yt_total_frames = y_parse_int(ln + 7, llen - 7);
            } else if (llen > 7 && y_empieza(ln, "START: ")) {
                yt_lote_start = y_parse_int(ln + 7, llen - 7);
            } else if (llen > 5 && y_empieza(ln, "PAL: ")) {
                yt_parsear_paleta(ln + 5, llen - 5);
            } else if (llen > 5 && y_empieza(ln, "SUB: ")) {
                y_copiar_utf8_vga(yt_sub_str, sizeof(yt_sub_str), ln + 5, llen - 5);
            }
        }
    }

    /* Si la respuesta llegó cortada, el último cuadro está incompleto: descartarlo
       (si no, se vería una franja negra en la parte de abajo) */
    if (cur_f >= 0 && cur_f == yt_lote_count - 1 && cur_r < YT_H) yt_lote_count--;

    if (yt_lote_count <= 0) {
        yt_lote_count   = old_count;
        yt_fps          = old_fps;
        yt_dur_seg      = old_dur;
        yt_total_frames = old_total;
        yt_lote_start   = old_start;
        return 0;
    }
    if (!yt_tiene_pal) yt_parsear_paleta("", 0);
    if (yt_total_frames <= 0) yt_total_frames = yt_lote_count;
    if (yt_dur_seg <= 0 && yt_fps > 0) yt_dur_seg = (yt_total_frames + yt_fps - 1) / yt_fps;
    return yt_lote_count;
}

/* Arma "/yt/batch?v=ID&start=N&count=M" */
static void yt_ruta_lote(const char *vid, int start, int count, char *ruta) {
    int p = 0;
    const char *p1 = "/yt/batch?v=";
    const char *p2 = "&start=";
    const char *p3 = "&count=";
    char ns[12], nc[8];
    y_u32_str((uint32_t)(start < 0 ? 0 : start), ns);
    y_u32_str((uint32_t)count, nc);

    for (int i = 0; p1[i]; i++) ruta[p++] = p1[i];
    for (int i = 0; vid[i] && p < 90; i++) ruta[p++] = vid[i];
    for (int i = 0; p2[i]; i++) ruta[p++] = p2[i];
    for (int i = 0; ns[i]; i++) ruta[p++] = ns[i];
    for (int i = 0; p3[i]; i++) ruta[p++] = p3[i];
    for (int i = 0; nc[i]; i++) ruta[p++] = nc[i];
    ruta[p] = '\0';
}

static int yt_descargar_lote(const char *vid, int start, int count, const char **err_out) {
    char ruta[140];
    yt_ruta_lote(vid, start, count, ruta);

    int code = 0;
    int n = net_http_get_ex(scholar_gateway_host(), scholar_gateway_port(), ruta, yt_rx_buf, YT_RX_SZ, &code, 1);
    if (n == -5) { if (err_out) *err_out = "Reproducción cancelada."; return -5; }
    if (n < 0) { if (err_out) *err_out = "Se perdió conexión con la pasarela de video."; return -2; }
    if (code == 404) { if (err_out) *err_out = "Actualiza tu pasarela a v4.2 o superior (falta /yt/batch)."; return -3; }
    if (code != 200) { if (err_out) *err_out = "La pasarela devolvió error al decodificar el video."; return -3; }

    int cnt = yt_parsear_batch(yt_rx_buf, n);
    if (cnt <= 0) { if (err_out) *err_out = "No se recibieron fotogramas válidos."; return -4; }
    return cnt;
}

/* ==================== REPRODUCTOR VGA 64x36 (MEDIOS BLOQUES ▀ + DAC) ==================== */
static void yt_pintar_frame(int fi, int estilo_ascii, int color_mode) {
    static const uint8_t rampa_ascii[10] = {
        ' ', '.', ':', '-', '=', '+', '*', '#', '%', '@'
    };

    for (int r = 0; r < YT_H; r++) {
        int y = YT_Y0 + 1 + r;
        for (int c = 0; c < YT_W; c++) {
            uint8_t t = yt_top[fi][r][c] & 0x0Fu;
            uint8_t b = yt_bot[fi][r][c] & 0x0Fu;

            if (!estilo_ascii) {
                /* Modo HD 16:9: 2 pixeles verticales por celda usando ▀ (0xDF) */
                uint8_t ct, cb;
                if (color_mode == 1) {
                    ct = yt_remap_gris[t];
                    cb = yt_remap_gris[b];
                } else if (color_mode == 2) {
                    ct = yt_remap_cls[t];
                    cb = yt_remap_cls[b];
                } else {
                    ct = t;
                    cb = b;
                }
                if (ct == cb) {
                    kvga_put_cell(YT_X0 + 1 + c, y, ' ', (uint8_t)((cb << 4) | cb));
                } else {
                    kvga_put_cell(YT_X0 + 1 + c, y, 0xDF, (uint8_t)((cb << 4) | ct));
                }
            } else {
                /* Modo ASCII clasico: caracter por luminancia promedio + color del pixel dominante */
                int lum_avg = ((int)yt_lum[t] + (int)yt_lum[b]) / 2;
                int br = (lum_avg * 9) / 63;
                if (br < 0) br = 0;
                if (br > 9) br = 9;
                uint8_t dom = (yt_lum[t] >= yt_lum[b]) ? t : b;
                uint8_t fg;
                if (color_mode == 1) fg = yt_remap_gris[dom];
                else if (color_mode == 2) fg = yt_remap_cls[dom];
                else fg = dom;
                kvga_put_cell(YT_X0 + 1 + c, y, (br == 0) ? ' ' : rampa_ascii[br], fg);
            }
        }
    }
}

static void yt_dibujar_hud(const char *titulo, int frame_abs, int total, int fps_cur,
                           int pausado, int estilo_ascii, int color_mode) {
    (void)estilo_ascii; (void)color_mode;

    char vacio[81];
    for (int i = 0; i < COLS; i++) vacio[i] = ' ';
    vacio[COLS] = '\0';

    /* Fila 0: Barra superior limpia con solo el titulo del video */
    kvga_texto_en(0, 0, 0xF0, vacio);
    kvga_texto_en(2, 0, 0xF0, "YOUTUBE  |");
    y_texto_trunc(14, 0, 64, 0xF0, titulo);

    /* Fila 1: Margen superior limpio (modo cine) */
    kvga_texto_en(0, 1, 0x0F, vacio);

    /* Fila 22: Estado, barra de progreso y tiempo alineados al video */
    kvga_texto_en(0, 22, 0x0F, vacio);
    kvga_texto_en(7, 22, pausado ? 0xF0 : 0x0F, pausado ? " || " : "  > ");

    int pct = (total > 1) ? ((frame_abs * 100) / (total - 1)) : 100;
    if (pct > 100) pct = 100;
    int llenos = (pct * 45) / 100;
    char bar[48];
    bar[0] = '[';
    for (int i = 0; i < 45; i++) bar[1 + i] = (i < llenos) ? '#' : '-';
    bar[46] = ']';
    bar[47] = '\0';
    kvga_texto_en(12, 22, 0x0F, bar);

    int cur_seg = (total > 0 && yt_dur_seg > 0) ? ((frame_abs * yt_dur_seg) / total) : 0;
    char t_cur[8], t_tot[8];
    y_mmss_str(cur_seg, t_cur);
    y_mmss_str(yt_dur_seg, t_tot);
    kvga_texto_en(60, 22, 0x0F, t_cur);
    kvga_texto_en(65, 22, 0x0F, " / ");
    kvga_texto_en(68, 22, 0x0F, t_tot);

    /* Fila 23: qué se está viendo. Si la pasarela no pudo bajar el video real,
       muestra una "vista previa" (imágenes sueltas del video, como un GIF): se
       avisa con el motivo para que el usuario sepa que no es un fallo de ARGOS. */
    kvga_texto_en(0, 23, 0x0F, vacio);
    if (y_empieza(yt_modo_str, "VIDEO")) {
        char linea[40], num[8];
        int p = 0;
        const char *a = "Video real a ";
        for (int i = 0; a[i]; i++) linea[p++] = a[i];
        y_u32_str((uint32_t)fps_cur, num);
        for (int i = 0; num[i]; i++) linea[p++] = num[i];
        const char *b = " cuadros/s";
        for (int i = 0; b[i]; i++) linea[p++] = b[i];
        linea[p] = '\0';
        kvga_texto_en(7, 23, 0x0F, linea);
    } else if (y_empieza(yt_modo_str, "DEMO")) {
        kvga_texto_en(7, 23, 0x0F, "Video de demostración integrado");
    } else {
        kvga_texto_en(1, 23, 0xF0, " VISTA PREVIA ");
        y_texto_trunc(16, 23, 63, 0x0F, yt_sub_str[0] ? yt_sub_str : "La pasarela no pudo bajar el video real.");
    }

    /* Fila 24: Controles esenciales */
    y_barra_inf_video("Espacio: Pausa   |   Izq/Der: Saltar   |   ESC: Volver", 1);
}

/* ==================== PRECARGA DEL TRAMO SIGUIENTE (doble búfer) ====================
 * Antes, al terminar los 30 cuadros de un tramo el reproductor se detenía a
 * descargar el siguiente: la imagen se congelaba y el video parecía un GIF.
 * Ahora, apenas empieza un tramo se pide el siguiente en segundo plano
 * (net_http_async_*): los bytes llegan a yt_rx_buf mientras se ven los cuadros
 * de yt_top/yt_bot. Al acabar el tramo solo queda interpretar el texto. */
static int yt_pre_activa = 0;   /* 1 = hay un tramo pedido en segundo plano */

static void yt_precarga_iniciar(const char *vid) {
    int tot = yt_total_frames > 0 ? yt_total_frames : 1;
    int siguiente = (yt_lote_start + yt_lote_count) % tot;
    char ruta[140];
    yt_ruta_lote(vid, siguiente, YT_BATCH, ruta);
    yt_pre_activa = (net_http_async_iniciar(scholar_gateway_host(), scholar_gateway_port(),
                                            ruta, yt_rx_buf, YT_RX_SZ) == 0);
}

static void yt_precarga_cancelar(void) {
    if (yt_pre_activa) net_http_async_cancelar();
    yt_pre_activa = 0;
}

/* Al terminar el tramo actual: espera (si hace falta) a que termine la precarga
 * y la convierte en el tramo actual.
 * Devuelve 1 = listo, 0 = falló (usar descarga normal), -1 = el usuario pulsó ESC. */
static int yt_precarga_usar(void) {
    if (!yt_pre_activa) return 0;
    if (!net_http_async_avanzar()) {
        /* La red va más lenta que el video: avisar y esperar sin congelar el teclado */
        y_barra_inf_video("Cargando el siguiente tramo del video... (ESC para salir)", 1);
        while (!net_http_async_avanzar()) {
            int k = teclado_poll_key();
            if (k == KEY_ESC || k == 'q' || k == 'Q') { yt_precarga_cancelar(); return -1; }
            reloj_hlt();
        }
    }
    yt_pre_activa = 0;
    int code = 0;
    int n = net_http_async_resultado(&code);
    if (n <= 0 || code != 200) return 0;
    return yt_parsear_batch(yt_rx_buf, n) > 0 ? 1 : 0;
}

static void youtube_reproducir_real(const char *vid, const char *titulo, const char *canal);

/* Mejora 9: mientras se ve un video, la cola de descargas no usa la red
 * (el video la necesita entera para ir fluido). */
static void youtube_reproducir(const char *vid, const char *titulo, const char *canal) {
    descargas_pausa_video(1);
    youtube_reproducir_real(vid, titulo, canal);
    descargas_pausa_video(0);
}

static void youtube_reproducir_real(const char *vid, const char *titulo, const char *canal) {
    kvga_barra_titulo("ARGOS - YOUTUBE");
    kvga_limpiar_area(1, 23, 0x07);
    kvga_dibujar_caja(YT_X0, YT_Y0, YT_W + 2, YT_H + 2, 0x00, 0x0F);

    kvga_texto_en(16, 9,  0x0E, "Cargando video, espera un momento...");
    y_texto_trunc(16, 11, 48, 0x0F, titulo);
    kvga_texto_en(16, 12, 0x07, "Canal: ");
    y_texto_trunc(23, 12, 38, 0x0B, canal);
    kvga_texto_en(16, 14, 0x08, "Pulsa ESC en cualquier momento para cancelar.");
    y_barra_inf("Cargando desde Internet...", 1);

    audit_registrar(LOG_INFO, kernel_usuario_corto(), "YT_PLAY", vid);

    const char *err = 0;
    int r = yt_descargar_lote(vid, 0, YT_BATCH, &err);
    /* La primera vez la pasarela puede tardar (yt-dlp descifra el enlace y ffmpeg
       arranca): si responde "aún sin cuadros", se reintenta unas veces antes de
       mostrar el error. Mientras tanto, ESC cancela. */
    for (int intento = 1; intento <= 4 && (r == -3 || r == -4); intento++) {
        y_barra_inf("La pasarela está preparando el video, un momento... (ESC para cancelar)", 1);
        uint32_t tw = reloj_ticks();
        while ((reloj_ticks() - tw) < 100u) {
            int kc = teclado_poll_key();
            if (kc == KEY_ESC) return;
            reloj_hlt();
        }
        r = yt_descargar_lote(vid, 0, YT_BATCH, &err);
    }
    if (r <= 0) {
        if (r == -5) return;
        kvga_dibujar_caja(9, 8, 62, 8, 0x1F, 0x1C);
        kvga_texto_en(12, 10, 0x1E, "No se pudo reproducir este video:");
        y_texto_trunc(12, 12, 56, 0x1F, err ? err : "Error desconocido");
        kvga_texto_en(12, 14, 0x1B, "Pulsa cualquier tecla para volver...");
        teclado_getkey();
        return;
    }

    /* Entrar en modo de reproduccion HD con paleta DAC + 16 fondos + cursor oculto */
    kvga_paleta_guardar();
    kvga_cursor_visible(0);
    kvga_limpiar_area(0, 24, 0x0F);
    kvga_dibujar_caja(YT_X0, YT_Y0, YT_W + 2, YT_H + 2, 0x00, 0x0F);

    int estilo_ascii = 0; /* 0 = HD 16:9 (64x36 ▀), 1 = ASCII clasico */
    int color_mode   = 0; /* 0 = DAC 16c video, 1 = 16 Grises DAC, 2 = VGA clasica */
    int pausado      = 0;
    int fps_cur      = yt_fps;
    int fi           = 0;
    int next_req     = -1;
    int fallos_seg   = 0;

    /* Reloj del video: el cuadro n debe verse en reloj_base + n * 100 / fps tics.
       Así 15 cuadros/s salen parejos aunque 100/15 no sea un número entero, y el
       tiempo de dibujar o de recibir datos no retrasa el video. */
    uint32_t reloj_base = reloj_ticks();
    int      n_cuadro   = 0;

    yt_aplicar_modo_color(color_mode);
    yt_precarga_iniciar(vid);

    while (1) {
        if (next_req >= 0) {
            /* Salto (flechas, R) o fallo de la precarga: descarga normal del tramo pedido */
            yt_precarga_cancelar();
            int destino = next_req;
            y_barra_inf_video("Cargando siguiente tramo del video desde Internet (ESC para salir)...", 1);
            int nr = yt_descargar_lote(vid, destino, YT_BATCH, &err);
            if (nr <= 0) {
                if (nr == -5) break;
                fallos_seg++;
                if (fallos_seg <= 3) {
                    y_barra_inf_video("Reintentando tramo de video... (pulsa ESC para salir)", 1);
                    uint32_t tw = reloj_ticks();
                    while ((reloj_ticks() - tw) < 60u) {
                        int kc = teclado_poll_key();
                        if (kc == KEY_ESC || kc == 'q' || kc == 'Q') goto salir_reproductor;
                        reloj_hlt();
                    }
                    continue; /* mantiene next_req = destino para reintentar limpiamente */
                }
                /* Si fallo 3 veces, pausar sobre el ultimo fotograma valido y permitir R o ESC */
                next_req = -1;
                fallos_seg = 0;
                if (fi >= yt_lote_count) fi = yt_lote_count > 0 ? yt_lote_count - 1 : 0;
                pausado = 1;
                y_barra_inf_video("Tramo lento/bloqueado. Pulsa R: Reiniciar | Der: Saltar | ESC: Salir", 1);
            } else {
                next_req = -1;
                fallos_seg = 0;
                yt_aplicar_modo_color(color_mode);
                fi = 0;
                yt_precarga_iniciar(vid);
            }
            reloj_base = reloj_ticks();
            n_cuadro = 0;
        }
        if (fi >= yt_lote_count) fi = 0;

        int tot = yt_total_frames > 0 ? yt_total_frames : 1;
        int frame_abs = (yt_lote_start + fi) % tot;
        yt_pintar_frame(fi, estilo_ascii, color_mode);
        yt_dibujar_hud(titulo, frame_abs, tot, fps_cur, pausado, estilo_ascii, color_mode);

        /* Si el video se atrasó mucho (más de 1/4 s), retomar el ritmo desde ahora
           en vez de pasar cuadros a toda prisa para "alcanzar" */
        int fps_ok = fps_cur > 0 ? fps_cur : 4;
        uint32_t toca = reloj_base + (uint32_t)(((n_cuadro + 1) * PIT_HZ) / fps_ok);
        if ((int32_t)(reloj_ticks() - toca) > 25) {
            reloj_base = reloj_ticks();
            n_cuadro = 0;
            toca = reloj_base + (uint32_t)(PIT_HZ / fps_ok);
        }

        while (1) {
            /* Mientras se espera el próximo cuadro, seguir bajando el tramo siguiente */
            if (yt_pre_activa) net_http_async_avanzar();

            int k = teclado_poll_key();
            if (k != 0) {
                if (k == KEY_ESC || k == 'q' || k == 'Q') goto salir_reproductor;
                if (k == ' ') {
                    pausado = !pausado;
                    yt_dibujar_hud(titulo, frame_abs, tot, fps_cur, pausado, estilo_ascii, color_mode);
                    reloj_base = reloj_ticks();
                    n_cuadro = 0;
                    toca = reloj_base + (uint32_t)(PIT_HZ / fps_ok);
                } else if (k == 'm' || k == 'M') {
                    estilo_ascii = !estilo_ascii;
                    yt_pintar_frame(fi, estilo_ascii, color_mode);
                    yt_dibujar_hud(titulo, frame_abs, tot, fps_cur, pausado, estilo_ascii, color_mode);
                } else if (k == 'c' || k == 'C') {
                    color_mode = (color_mode + 1) % 3;
                    yt_aplicar_modo_color(color_mode);
                    yt_pintar_frame(fi, estilo_ascii, color_mode);
                    yt_dibujar_hud(titulo, frame_abs, tot, fps_cur, pausado, estilo_ascii, color_mode);
                } else if (k == '+' || k == '=' || k == '-' || k == '_') {
                    if ((k == '+' || k == '=') && fps_cur < YT_FPS_MAX) fps_cur++;
                    if ((k == '-' || k == '_') && fps_cur > 1) fps_cur--;
                    fps_ok = fps_cur;
                    reloj_base = reloj_ticks();
                    n_cuadro = 0;
                    toca = reloj_base + (uint32_t)(PIT_HZ / fps_ok);
                    yt_dibujar_hud(titulo, frame_abs, tot, fps_cur, pausado, estilo_ascii, color_mode);
                } else if (k == KEY_RIGHT) {
                    int salto = (fps_cur * 6 > YT_BATCH) ? (fps_cur * 6) : YT_BATCH;
                    next_req = (frame_abs + salto) % tot;
                    break;
                } else if (k == KEY_LEFT) {
                    int salto = (fps_cur * 6 > YT_BATCH) ? (fps_cur * 6) : YT_BATCH;
                    next_req = (frame_abs + tot - (salto % tot)) % tot;
                    break;
                } else if (k == KEY_PGDN) {
                    int salto = (fps_cur * 30 > YT_BATCH) ? (fps_cur * 30) : YT_BATCH;
                    next_req = (frame_abs + salto) % tot;
                    break;
                } else if (k == KEY_PGUP) {
                    int salto = (fps_cur * 30 > YT_BATCH) ? (fps_cur * 30) : YT_BATCH;
                    next_req = (frame_abs + tot - (salto % tot)) % tot;
                    break;
                } else if (k == 'r' || k == 'R') {
                    next_req = 0;
                    break;
                }
            }

            if (!pausado && (int32_t)(reloj_ticks() - toca) >= 0) {
                fi++;
                n_cuadro++;
                if (fi >= yt_lote_count) {
                    /* Fin del tramo: pasar al que se bajó en segundo plano */
                    int u = yt_precarga_usar();
                    if (u < 0) goto salir_reproductor;
                    if (u > 0) {
                        fi = 0;
                        yt_aplicar_modo_color(color_mode);   /* paleta del tramo nuevo */
                        yt_precarga_iniciar(vid);
                    } else {
                        next_req = (yt_lote_start + yt_lote_count) % tot;
                    }
                }
                break;
            }
            reloj_hlt();
        }
    }

salir_reproductor:
    yt_precarga_cancelar();
    kvga_paleta_restaurar(1);
    kvga_cursor_visible(1);
    reloj_refrescar_barra();
}

/* ==================== LISTA INTERACTIVA DE VIDEOS ==================== */
static void pantalla_buscando_yt(const char *query) {
    kvga_barra_titulo("ARGOS YOUTUBE - BUSCANDO VIDEOS...");
    kvga_limpiar_area(1, 23, kcol_fondo());
    kvga_dibujar_caja(12, 8, 56, 7, kcol_caja(), kcol_borde());
    kvga_texto_en(15, 10, kcol_caja_tit(), "Buscando en YouTube vía TCP/IP...");
    kvga_texto_en(15, 11, kcol_caja(), "Tema    : ");
    y_texto_trunc(25, 11, 40, kcol_borde(), query);
    kvga_texto_en(15, 12, kcol_caja_ten(), "Pasarela: ");
    y_texto_trunc(25, 12, 40, kcol_caja_ten(), scholar_gateway_str());
    y_barra_inf("Pulsa ESC si deseas cancelar la búsqueda...", 1);
}

static void yt_visor_lista(void) {
    int sel = 0;
    char aviso[76] = "";

    while (1) {
        if (sel >= yt_num_res) sel = yt_num_res > 0 ? yt_num_res - 1 : 0;

        kvga_barra_titulo("ARGOS YOUTUBE HD - BUSCADOR DE VIDEOS 16:9");
        kvga_limpiar_area(1, 23, kcol_fondo());

        kvga_texto_en(2, 2, kcol_acento(), "Búsqueda: ");
        y_texto_trunc(12, 2, 34, kcol_dato(), yt_ult_q);
        kvga_texto_en(47, 2, kcol_tenue(), "| Fuente: ");
        y_texto_trunc(57, 2, 22, kcol_ok(), yt_fuente);

        kvga_dibujar_caja(2, 3, 76, 10, kcol_fondo(), kcol_acento());

        char pg_s[8], tot_s[10];
        y_u32_str((uint32_t)yt_pagina, pg_s);
        kvga_texto_en(4, 4, kcol_titulo(), "VIDEOS (Pág ");
        kvga_texto_en(16, 4, kcol_aviso(), pg_s);
        int hx = 16 + y_slen(pg_s);
        kvga_texto_en(hx, 4, kcol_titulo(), ")");
        hx += 2;
        if (yt_tot_res > 0) {
            y_u32_str((uint32_t)yt_tot_res, tot_s);
            kvga_texto_en(hx, 4, kcol_tenue(), "Cargados: ");
            kvga_texto_en(hx + 10, 4, kcol_dato(), tot_s);
            if (yt_hay_mas) kvga_texto_en(hx + 10 + y_slen(tot_s), 4, kcol_ok(), "+");
        }
        if (yt_pagina > 1 && yt_hay_mas)
            kvga_texto_en(53, 4, kcol_ok(), "< Izq: Ant | Der: Sig >");
        else if (yt_hay_mas)
            kvga_texto_en(55, 4, kcol_ok(), "Der / AvPág: Más >");
        else if (yt_pagina > 1)
            kvga_texto_en(54, 4, kcol_aviso(), "< Izq: Ant (Última)");
        else
            kvga_texto_en(60, 4, kcol_tenue(), "(Página única)");

        for (int i = 0; i < yt_num_res && i < YT_MAX_RES; i++) {
            int y = 5 + i;
            int is_sel = (i == sel);
            uint8_t col = is_sel ? kcol_sel() : kcol_fondo();
            char bg[75];
            for (int c = 0; c < 74; c++) bg[c] = ' ';
            bg[74] = '\0';
            kvga_texto_en(3, y, col, bg);

            uint32_t gnum = (uint32_t)((yt_pagina - 1) * YT_MAX_RES + i + 1);
            char gbuf[8];
            y_u32_str(gnum, gbuf);
            char pref[12];
            int pp = 0;
            pref[pp++] = is_sel ? '>' : ' ';
            pref[pp++] = ' ';
            for (int k = 0; gbuf[k] && pp < 8; k++) pref[pp++] = gbuf[k];
            pref[pp++] = '.';
            pref[pp++] = ' ';
            pref[pp] = '\0';

            kvga_texto_en(3, y, is_sel ? kcol_sel() : kcol_aviso(), pref);
            int tx = 3 + pp;
            int max_tw = (65 > tx) ? (65 - tx) : 44;
            y_texto_trunc(tx, y, max_tw, is_sel ? kcol_sel() : kcol_dato(), yt_res[i].title);
            kvga_texto_en(66, y, is_sel ? kcol_sel() : kcol_tenue(), "[");
            y_texto_trunc(67, y, 8, is_sel ? kcol_sel() : kcol_acento(), yt_res[i].duration);
            kvga_texto_en(75, y, is_sel ? kcol_sel() : kcol_tenue(), "]");
        }

        const yt_item_t *v = &yt_res[sel];
        kvga_dibujar_caja(2, 14, 76, 8, kcol_caja(), kcol_borde());
        kvga_texto_en(4, 15, kcol_caja_tit(), "DETALLE DEL VIDEO SELECCIONADO");

        kvga_texto_en(4, 16, kcol_borde(), "Título  : ");
        y_texto_trunc(14, 16, 62, kcol_caja(), v->title);

        kvga_texto_en(4, 17, kcol_borde(), "Canal   : ");
        y_texto_trunc(14, 17, 34, kcol_caja(), v->channel);
        kvga_texto_en(50, 17, kcol_borde(), "Duración: ");
        y_texto_trunc(60, 17, 15, kcol_caja_tit(), v->duration);

        kvga_texto_en(4, 18, kcol_borde(), "Vistas  : ");
        y_texto_trunc(14, 18, 34, kcol_caja_ten(), v->views);
        kvga_texto_en(50, 18, kcol_borde(), "ID      : ");
        kvga_texto_en(60, 18, kcol_caja(), v->id);

        char enlace[48] = "https://youtu.be/";
        int ep = 17;
        for (int i = 0; v->id[i] && ep < 46; i++) enlace[ep++] = v->id[i];
        enlace[ep] = '\0';
        kvga_texto_en(4, 19, kcol_borde(), "Enlace  : ");
        kvga_texto_en(14, 19, kcol_caja_ten(), y_empieza(v->id, "DEMO_") ? "(Demo HD 64x36 integrado en pasarela)" : enlace);

        kvga_texto_en(4, 20, kcol_caja_tit(), "Enter: Reproducir HD 16:9  |  Izq/Der: Ver más páginas de videos.");

        kvga_texto_en(3, 23, kcol_acento(), "Enter: Ver | Izq/Der: Más págs | N: Buscar | D: Demos | C: URL | ESC");
        if (aviso[0]) {
            y_barra_inf(aviso, 1);
            aviso[0] = '\0';
        } else {
            y_barra_inf("Arr/Abj o 1-6: Elegir | Izq/Der/RePág/AvPág: Cambiar página | Enter: Ver", 0);
        }
        kset_cursor(3, 5 + sel);

        int k = teclado_getkey();
        if (k == KEY_ESC || k == 'q' || k == 'Q') break;
        else if (k == KEY_UP) sel = (sel + yt_num_res - 1) % yt_num_res;
        else if (k == KEY_DOWN) sel = (sel + 1) % yt_num_res;
        else if (k == KEY_RIGHT || k == KEY_PGDN || k == '>' || k == '.') {
            if (!yt_hay_mas) {
                y_scpy(aviso, "Ya estás en la última página de videos disponibles.", sizeof(aviso));
            } else {
                pantalla_buscando_yt(yt_ult_q);
                const char *err = 0;
                int r = yt_ejecutar_busqueda(yt_ult_q, yt_pagina + 1, &err);
                if (r > 0) sel = 0;
                else if (r != -5) y_scpy(aviso, err ? err : "No hay más videos disponibles.", sizeof(aviso));
            }
        } else if (k == KEY_LEFT || k == KEY_PGUP || k == '<' || k == ',') {
            if (yt_pagina <= 1) {
                y_scpy(aviso, "Ya estás en la página 1.", sizeof(aviso));
            } else {
                pantalla_buscando_yt(yt_ult_q);
                const char *err = 0;
                int r = yt_ejecutar_busqueda(yt_ult_q, yt_pagina - 1, &err);
                if (r > 0) sel = 0;
                else if (r != -5) y_scpy(aviso, err ? err : "No se pudo cargar la página anterior.", sizeof(aviso));
            }
        } else if (k >= '1' && k <= '6') {
            int idx = k - '1';
            if (idx < yt_num_res) {
                sel = idx;
                youtube_reproducir(yt_res[sel].id, yt_res[sel].title, yt_res[sel].channel);
            }
        } else if (k == KEY_ENTER) {
            youtube_reproducir(v->id, v->title, v->channel);
        } else if (k == 'c' || k == 'C' || k == KEY_CTRL_C) {
            clip_copiar(enlace, y_slen(enlace));
            y_scpy(aviso, "Enlace copiado al portapapeles (usa Ctrl+V)", sizeof(aviso));
        } else if (k == 'd' || k == 'D') {
            pantalla_buscando_yt("demo");
            const char *err = 0;
            if (yt_ejecutar_busqueda("demo", 1, &err) > 0) sel = 0;
            else y_scpy(aviso, err ? err : "No se pudieron cargar los demos.", sizeof(aviso));
        } else if (k == 'n' || k == 'N') {
            char nq[76] = "";
            if (y_popup("Buscar en YouTube HD 16:9", "Video: ", nq, 72) && nq[0]) {
                pantalla_buscando_yt(nq);
                const char *err = 0;
                if (yt_ejecutar_busqueda(nq, 1, &err) > 0) sel = 0;
                else y_scpy(aviso, err ? err : "Sin resultados.", sizeof(aviso));
            }
        }
    }
}

/* ==================== PUNTOS DE ENTRADA (MENU Y CONSOLA) ==================== */
void youtube_abrir_demos(void) {
    pantalla_buscando_yt("demo");
    const char *err = 0;
    if (yt_ejecutar_busqueda("demo", 1, &err) > 0) {
        yt_visor_lista();
    } else {
        kvga_barra_titulo("ARGOS YOUTUBE - AVISO");
        kvga_limpiar_area(1, 23, kcol_fondo());
        kvga_dibujar_caja(8, 8, 64, 8, kcol_caja(), 0x1C);
        kvga_texto_en(11, 10, kcol_caja_tit(), "No se pudo conectar con YouTube HD:");
        y_texto_trunc(11, 12, 58, kcol_caja(), err ? err : "Error de red");
        kvga_texto_en(11, 14, kcol_borde(), "Pulsa cualquier tecla para volver...");
        teclado_getkey();
    }
}

void youtube_abrir_desde_menu(void) {
    char tema[76];
    y_scpy(tema, yt_ult_q, sizeof(tema));
    if (!y_popup("YouTube HD 16:9 (64x36 + Paleta DAC)", "Buscar: ", tema, 72)) return;
    if (!tema[0]) y_scpy(tema, "demo", sizeof(tema));

    pantalla_buscando_yt(tema);
    const char *err = 0;
    int r = yt_ejecutar_busqueda(tema, 1, &err);
    if (r > 0) {
        yt_visor_lista();
    } else if (r != -5) {
        kvga_barra_titulo("ARGOS YOUTUBE - AVISO");
        kvga_limpiar_area(1, 23, kcol_fondo());
        kvga_dibujar_caja(8, 8, 64, 9, kcol_caja(), 0x1C);
        kvga_texto_en(11, 10, kcol_caja_tit(), "No se pudo completar la búsqueda:");
        y_texto_trunc(11, 12, 58, kcol_caja(), err ? err : "Sin resultados.");
        kvga_texto_en(11, 14, kcol_caja_ten(), "Revisa que la pasarela esté encendida (nube o tu PC).");
        kvga_texto_en(11, 15, kcol_borde(), "Pulsa cualquier tecla para volver...");
        teclado_getkey();
    }
}

void youtube_cmd(const char *args) {
    while (*args == ' ') args++;
    if (!*args) {
        youtube_abrir_desde_menu();
        kclear();
        return;
    }
    if (y_igual(args, "demo") || y_igual(args, "demos")) {
        youtube_abrir_demos();
        kclear();
        return;
    }
    if (y_empieza(args, "id ") && args[3] != '\0') {
        const char *vid = args + 3;
        while (*vid == ' ') vid++;
        youtube_reproducir(vid, vid, "YouTube Directo");
        kclear();
        return;
    }

    pantalla_buscando_yt(args);
    const char *err = 0;
    int r = yt_ejecutar_busqueda(args, 1, &err);
    if (r > 0) {
        yt_visor_lista();
        kclear();
        kset_color(0x0A); kprint("ARGOS YouTube: ");
        kset_color(0x07); kprint("sesión finalizada.\n");
    } else {
        kclear();
        kset_color(0x0C); kprint("ARGOS YouTube - ");
        kset_color(0x07); kprint(err ? err : "Sin resultados."); kprint("\n");
    }
}
