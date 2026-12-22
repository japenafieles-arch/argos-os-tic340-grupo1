/*
 * Modulo 6: Motor de Busqueda Academico vinculado con Google Academico
 *  - Utiliza la pila TCP/IP + HTTP/1.1 real de ARGOS OS (net_http_get)
 *  - Se conecta a la pasarela HTTP->HTTPS del host (por defecto 10.0.2.2:47810 en VirtualBox NAT)
 *  - Interfaz interactiva 80x25: navegar resultados, ver resumen/enlace/APA,
 *    copiar cita al portapapeles (Ctrl+V) y guardar citas en TIC340FS
 */
#include "scholar.h"
#include "multitarea.h"
#include "descargas.h"
#include "net.h"
#include "fs.h"
#include "teclado.h"
#include "audit.h"
#include "reloj.h"
#include "navegador.h"

#define COLS 80
#define MAX_SCHOLAR_RES 6
#define SCHOLAR_RX_SZ   12288

typedef struct {
    char title[144];
    char authors[104];
    char year[8];
    char cites[12];
    char url[144];
    char snippet[224];
    char apa[264];
    char rid[12];      /* ID corto en la pasarela para leer el artículo (Modulo 10) */
    char haspdf;       /* 1 si la pasarela conoce un PDF libre del artículo */
} scholar_item_t;

extern void kprint(const char *s);
extern void kputc(char c);
extern void kset_color(uint8_t c);
extern void kprint_dec(uint32_t v);
extern void kclear(void);
extern void kvga_texto_en(int x, int y, uint8_t color, const char *s);
extern void kvga_dibujar_caja(int x0, int y0, int ancho, int alto, uint8_t fondo, uint8_t borde);
extern void kvga_barra_titulo(const char *t);
extern void kvga_limpiar_area(int y_ini, int y_fin, uint8_t color);
extern void kset_cursor(int x, int y);
extern const char *kernel_usuario_corto(void);

#ifndef SCHOLAR_DEFAULT_HOST
#define SCHOLAR_DEFAULT_HOST "auto"
#endif
#ifndef SCHOLAR_DEFAULT_PORT
#define SCHOLAR_DEFAULT_PORT 47810
#endif

static char     gw_host[64] = "10.0.2.2";
static uint16_t gw_port     = 47810;
static char     gw_label[80] = "10.0.2.2:47810";

/* Puertos donde puede estar la pasarela en tu PC, en orden. Se usa un puerto
 * poco común (47810) porque el 8080 lo suelen ocupar otros programas; si está
 * ocupado, la pasarela usa el siguiente. 8080 queda al final por compatibilidad
 * con pasarelas antiguas. */
static const uint16_t puertos_locales[] = { 47810, 47811, 47812, 8080 };
#define N_PUERTOS_LOCALES ((int)(sizeof(puertos_locales) / sizeof(puertos_locales[0])))
static int      gw_en_nube  = 0;

static char           rx_buf[SCHOLAR_RX_SZ];
static scholar_item_t resultados[MAX_SCHOLAR_RES];
static scholar_item_t tmp_resultados[MAX_SCHOLAR_RES];
static int            num_resultados = 0;
static int            pagina_actual  = 1;
static int            hay_mas_pags   = 0;
static uint32_t       total_est      = 0;
static char           fuente_actual[52] = "";
static char           ultima_consulta[96] = "";

static int s_slen(const char *s) { int n = 0; while (s[n]) n++; return n; }

static int s_igual(const char *a, const char *b) {
    while (*a && *a == *b) { a++; b++; }
    return *a == *b;
}

static int s_empieza(const char *s, const char *pre) {
    while (*pre) { if (*s++ != *pre++) return 0; }
    return 1;
}

static void s_scpy(char *d, const char *s, int max) {
    int i = 0;
    while (i < max - 1 && s && s[i]) { d[i] = s[i]; i++; }
    d[i] = '\0';
}

static void s_u32_str(uint32_t v, char *out) {
    char tmp[12];
    int n = 0;
    do { tmp[n++] = (char)('0' + (v % 10u)); v /= 10u; } while (v);
    for (int i = 0; i < n; i++) out[i] = tmp[n - 1 - i];
    out[n] = '\0';
}

static uint32_t s_parse_u32(const char *s, int len) {
    uint32_t v = 0;
    for (int i = 0; i < len && s[i] >= '0' && s[i] <= '9'; i++) {
        v = v * 10u + (uint32_t)(s[i] - '0');
    }
    return v;
}

static void actualizar_gw_label(void) {
    int p = 0;
    for (int i = 0; gw_host[i] && p < 68; i++) gw_label[p++] = gw_host[i];
    gw_label[p++] = ':';
    char tmp[8];
    uint32_t v = gw_port;
    int n = 0;
    do { tmp[n++] = (char)('0' + (v % 10)); v /= 10; } while (v);
    while (n-- && p < 79) gw_label[p++] = tmp[n];
    gw_label[p] = '\0';
}

static void ip_a_str(uint32_t ip, char *out) {
    int p = 0;
    for (int k = 3; k >= 0; k--) {
        uint32_t oct = (ip >> (k * 8)) & 0xFFu;
        char tmp[4]; int n = 0;
        do { tmp[n++] = (char)('0' + (oct % 10)); oct /= 10; } while (oct);
        while (n--) out[p++] = tmp[n];
        if (k > 0) out[p++] = '.';
    }
    out[p] = '\0';
}

/* ---------- Configuración de la pasarela ----------
 * ARGOS no tiene HTTPS (cifrado TLS), así que no puede hablar directo con
 * Google Académico ni con YouTube. Por eso usa una "pasarela": un programa
 * en Python que recibe pedidos HTTP simples de ARGOS y los reenvía por HTTPS.
 *
 * Orden para elegir la pasarela al arrancar:
 *   1) El archivo pasarela.cfg de la raíz (lo escribe "scholar gw" o el menú).
 *   2) El host fijado al compilar (make SCHOLAR_HOST=...).
 *   3) Modo "auto": la puerta de enlace que dio el DHCP (en VirtualBox NAT y
 *      QEMU es 10.0.2.2, que es tu propio PC) en el puerto 47810 (o 47811, 47812...).
 */
#define PASARELA_CFG "pasarela.cfg"

/* 1 si el texto tiene alguna letra: entonces es un dominio (ej. x.fly.dev) y no una IP */
static int s_tiene_letra(const char *s) {
    for (; *s; s++) if ((*s >= 'a' && *s <= 'z') || (*s >= 'A' && *s <= 'Z')) return 1;
    return 0;
}

/* 1 si el host es una dirección de red local (10.x, 192.168.x, 172.16-31.x, 127.x):
 * entonces la pasarela está en tu PC o en tu red; si no, está en Internet (nube). */
static int s_es_local(const char *h) {
    if (s_tiene_letra(h)) return 0;
    if (s_empieza(h, "10.") || s_empieza(h, "192.168.") || s_empieza(h, "127.")) return 1;
    if (s_empieza(h, "172.")) {
        int v = 0;
        for (const char *q = h + 4; *q >= '0' && *q <= '9'; q++) v = v * 10 + (*q - '0');
        return v >= 16 && v <= 31;
    }
    return 0;
}

/* Separa "host[:puerto]" en sus partes. Devuelve 0 si es válido.
 * Sin puerto: 47810 para direcciones locales (pasarela en tu PC) y 80 para la nube. */
static int parsear_host_puerto(const char *txt, char *host, int max_host, uint16_t *port) {
    while (*txt == ' ') txt++;
    int hi = 0;
    while (*txt && *txt != ':' && *txt != ' ' && *txt != '\n' && *txt != '\r' && hi < max_host - 1)
        host[hi++] = *txt++;
    host[hi] = '\0';
    if (!host[0]) return -1;
    *port = s_es_local(host) ? 47810 : 80;
    if (*txt == ':') {
        txt++;
        uint32_t v = 0;
        int dig = 0;
        while (*txt >= '0' && *txt <= '9') { v = v * 10u + (uint32_t)(*txt - '0'); txt++; dig++; }
        if (!dig || v < 1 || v > 65535) return -2;
        *port = (uint16_t)v;
    }
    return 0;
}

/* Modo automático: usar la puerta de enlace del DHCP (el PC anfitrión) */
static void usar_modo_auto(void) {
    uint32_t gw = net_mi_gw();
    if (gw != 0) ip_a_str(gw, gw_host);
    else s_scpy(gw_host, "10.0.2.2", sizeof(gw_host));
    gw_port = puertos_locales[0];
    gw_en_nube = 0;
}

void scholar_init(void) {
    /* 1) ¿Hay una pasarela guardada por el usuario? */
    char cfg[96];
    int n = fs_leer_raiz_archivo(PASARELA_CFG, cfg, sizeof(cfg));
    if (n > 0 && !s_empieza(cfg, "auto")) {
        char h[64]; uint16_t pt = 0;
        if (parsear_host_puerto(cfg, h, sizeof(h), &pt) == 0) {
            s_scpy(gw_host, h, sizeof(gw_host));
            gw_port = pt;
            gw_en_nube = !s_es_local(h);
            actualizar_gw_label();
            return;
        }
    }
    /* 2) Host fijado al compilar, o 3) modo automático */
    if (n <= 0 && !s_igual(SCHOLAR_DEFAULT_HOST, "auto") && SCHOLAR_DEFAULT_HOST[0] != '\0') {
        s_scpy(gw_host, SCHOLAR_DEFAULT_HOST, sizeof(gw_host));
        gw_port = (uint16_t)SCHOLAR_DEFAULT_PORT;
        gw_en_nube = 1;
    } else {
        usar_modo_auto();
    }
    actualizar_gw_label();
}

/* Cambia la pasarela desde el menú o la consola y la guarda en pasarela.cfg.
 * texto: "auto", "10.0.2.2:47810", "mi-app.fly.dev", etc.
 * Devuelve 0 si se aplicó (aunque no se pudiera guardar: ver *err_out). */
int scholar_configurar_pasarela(const char *texto, const char **err_out) {
    SECCION_CRITICA;
    if (err_out) *err_out = 0;
    while (*texto == ' ') texto++;
    if (s_empieza(texto, "auto")) {
        usar_modo_auto();
    } else {
        char h[64]; uint16_t pt = 0;
        int r = parsear_host_puerto(texto, h, sizeof(h), &pt);
        if (r == -1) { if (err_out) *err_out = "Dirección vacía o inválida."; return -1; }
        if (r == -2) { if (err_out) *err_out = "Puerto inválido (debe ser 1..65535)."; return -1; }
        s_scpy(gw_host, h, sizeof(gw_host));
        gw_port = pt;
        gw_en_nube = !s_es_local(h);
    }
    actualizar_gw_label();

    /* Guardar para el próximo arranque ("auto" también se guarda) */
    char linea[90];
    s_scpy(linea, s_empieza(texto, "auto") ? "auto" : gw_label, sizeof(linea) - 1);
    int l = s_slen(linea);
    linea[l] = '\n'; linea[l + 1] = '\0';
    const char *e = 0;
    if (fs_guardar_raiz_archivo(PASARELA_CFG, linea, &e) != 0) {
        if (err_out) *err_out = e ? e : "No se pudo guardar pasarela.cfg";
    } else {
        fs_save_silencioso(&e);
    }
    return 0;
}

/* 1 si el texto (de largo n) contiene el patrón */
static int s_contiene(const char *s, int n, const char *pat) {
    int m = s_slen(pat);
    for (int i = 0; i + m <= n; i++) {
        int k = 0;
        while (k < m && s[i + k] == pat[k]) k++;
        if (k == m) return 1;
    }
    return 0;
}

/* 1 si en host:puerto responde de verdad una pasarela de ARGOS.
 * No basta con que algo conteste: otro programa del PC podría usar ese puerto,
 * por eso se exige que /health diga "ARGOS". */
static int es_pasarela_argos(const char *h, uint16_t p) {
    int code = 0;
    int n = net_http_get(h, p, "/health", rx_buf, 1024, &code);
    return n > 0 && code == 200 && s_contiene(rx_buf, n, "ARGOS");
}

/* Busca la pasarela en tu PC (puerta de enlace del DHCP, 10.0.2.2) probando
 * los puertos de puertos_locales[]. Se usa si la de la nube no responde, o si
 * la del PC cambió de puerto. Si la encuentra, la usa durante esta sesión sin
 * tocar pasarela.cfg. Devuelve 0 si la encontró. */
int scholar_respaldo_local(void) {
    SECCION_CRITICA;
    if (!net_tiene_ip()) return -1;
    char h[16];
    uint32_t gw = net_mi_gw();
    if (gw != 0) ip_a_str(gw, h); else s_scpy(h, "10.0.2.2", sizeof(h));
    for (int i = 0; i < N_PUERTOS_LOCALES; i++) {
        uint16_t p = puertos_locales[i];
        if (!gw_en_nube && gw_port == p && s_igual(gw_host, h)) continue;  /* ya probado */
        if (es_pasarela_argos(h, p)) {
            s_scpy(gw_host, h, sizeof(gw_host));
            gw_port = p;
            gw_en_nube = 0;
            actualizar_gw_label();
            return 0;
        }
    }
    return -1;
}

const char *scholar_gateway_str(void) {
    return gw_label;
}

const char *scholar_gateway_host(void) {
    return gw_host;
}

uint16_t scholar_gateway_port(void) {
    return gw_port;
}

int scholar_gateway_en_nube(void) {
    return gw_en_nube;
}

/* Convierte UTF-8 del servidor a glifos 1-byte VGA de ARGOS (para TUI, edit y clip) */
static uint8_t s_utf8_vga(uint8_t a, uint8_t b) {
    if (a == 0xC3) {
        switch (b) {
            case 0x81: return 0x9B; /* Á */
            case 0x89: return 0x90; /* É */
            case 0x8D: return 0x9C; /* Í */
            case 0x93: return 0x9D; /* Ó */
            case 0x9A: return 0x9E; /* Ú */
            case 0x91: return 0xA5; /* Ñ */
            case 0x9C: return 0x9A; /* Ü */
            case 0xA1: return 0xA0; /* á */
            case 0xA9: return 0x82; /* é */
            case 0xAD: return 0xA1; /* í */
            case 0xB3: return 0xA2; /* ó */
            case 0xBA: return 0xA3; /* ú */
            case 0xB1: return 0xA4; /* ñ */
            case 0xBC: return 0x81; /* ü */
        }
    } else if (a == 0xC2) {
        switch (b) {
            case 0xBF: return 0xA8; /* ¿ */
            case 0xA1: return 0xAD; /* ¡ */
            case 0xBA: return 0xA7; /* º */
            case 0xB0: return 0xF8; /* ° */
        }
    }
    return '?';
}

static void copiar_utf8_a_vga(char *dst, int max_len, const char *src, int src_len) {
    int o = 0;
    for (int i = 0; i < src_len && o < max_len - 1; ) {
        uint8_t c = (uint8_t)src[i];
        if ((c == 0xC3 || c == 0xC2) && i + 1 < src_len && ((uint8_t)src[i + 1] & 0xC0) == 0x80) {
            dst[o++] = (char)s_utf8_vga(c, (uint8_t)src[i + 1]);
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

/* Codifica la consulta (que puede contener glifos 1-byte VGA en español) a UTF-8 URL-encoded */
static void url_append_pct(char *out, int *pos, int max_len, uint8_t b) {
    static const char hx[] = "0123456789ABCDEF";
    if (*pos + 3 >= max_len) return;
    out[(*pos)++] = '%';
    out[(*pos)++] = hx[(b >> 4) & 0xF];
    out[(*pos)++] = hx[b & 0xF];
}

static void vga_a_utf8_url(const char *in, char *out, int max_len) {
    int p = 0;
    for (int i = 0; in[i] && p < max_len - 7; i++) {
        uint8_t c = (uint8_t)in[i];
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.') {
            out[p++] = (char)c;
        } else if (c == ' ') {
            out[p++] = '+';
        } else if (c < 0x80) {
            url_append_pct(out, &p, max_len, c);
        } else {
            /* Mapear glifo VGA español a UTF-8 2 bytes */
            uint8_t b1 = 0xC3, b2 = 0;
            switch (c) {
                case 0xA0: b2 = 0xA1; break; /* á */
                case 0x82: b2 = 0xA9; break; /* é */
                case 0xA1: b2 = 0xAD; break; /* í */
                case 0xA2: b2 = 0xB3; break; /* ó */
                case 0xA3: b2 = 0xBA; break; /* ú */
                case 0xA4: b2 = 0xB1; break; /* ñ */
                case 0x81: b2 = 0xBC; break; /* ü */
                case 0x9B: b2 = 0x81; break; /* Á */
                case 0x90: b2 = 0x89; break; /* É */
                case 0x9C: b2 = 0x8D; break; /* Í */
                case 0x9D: b2 = 0x93; break; /* Ó */
                case 0x9E: b2 = 0x9A; break; /* Ú */
                case 0xA5: b2 = 0x91; break; /* Ñ */
                case 0x9A: b2 = 0x9C; break; /* Ü */
                default: b1 = 0; break;
            }
            if (b1 && b2) {
                url_append_pct(out, &p, max_len, b1);
                url_append_pct(out, &p, max_len, b2);
            }
        }
    }
    out[p] = '\0';
}

/* ---------- Parseo de respuesta estructurada de la pasarela ---------- */
static void limpiar_item(scholar_item_t *it) {
    it->title[0] = '\0';
    it->authors[0] = '\0';
    it->year[0] = '\0';
    it->cites[0] = '\0';
    it->url[0] = '\0';
    it->snippet[0] = '\0';
    it->apa[0] = '\0';
    it->rid[0] = '\0';
    it->haspdf = 0;
}

static int hdr_es_chunked(const char *hdr, int hdr_len) {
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

static int decodificar_chunked_inplace(char *buf, int len) {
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
            dig++;
            r++;
        }
        if (dig == 0) break;
        while (r < len && buf[r] != '\n') r++;
        if (r < len) r++; /* saltar '\n' */
        if (csize == 0) break;
        for (int k = 0; k < csize && r < len; k++) buf[w++] = buf[r++];
    }
    return w;
}

static int parsear_respuesta(char *raw, int total_len) {
    /* Saltar cabeceras HTTP (\r\n\r\n) */
    int body = -1;
    for (int i = 0; i + 3 < total_len; i++) {
        if (raw[i] == '\r' && raw[i + 1] == '\n' &&
            raw[i + 2] == '\r' && raw[i + 3] == '\n') {
            body = i + 4;
            break;
        }
    }
    if (body < 0) return -1;

    if (hdr_es_chunked(raw, body)) {
        int new_body_len = decodificar_chunked_inplace(raw + body, total_len - body);
        total_len = body + new_body_len;
    }

    int tmp_num = 0;
    int tmp_more = -1;
    uint32_t tmp_tot = 0;
    char tmp_fuente[52];
    s_scpy(tmp_fuente, "Google Scholar", sizeof(tmp_fuente));
    int cur = -1;

    int i = body;
    while (i < total_len) {
        int j = i;
        while (j < total_len && raw[j] != '\n') j++;
        int llen = j - i;
        if (llen > 0 && raw[i + llen - 1] == '\r') llen--;

        const char *ln = raw + i;
        if (llen == 3 && ln[0] == '-' && ln[1] == '-' && ln[2] == '-') {
            if (tmp_num < MAX_SCHOLAR_RES) {
                cur = tmp_num++;
                limpiar_item(&tmp_resultados[cur]);
            } else {
                cur = -1;
            }
        } else if (llen == 3 && ln[0] == 'E' && ln[1] == 'N' && ln[2] == 'D') {
            break;
        } else if (llen > 8 && s_empieza(ln, "SOURCE: ")) {
            copiar_utf8_a_vga(tmp_fuente, sizeof(tmp_fuente), ln + 8, llen - 8);
        } else if (cur < 0 && llen > 6 && s_empieza(ln, "MORE: ")) {
            tmp_more = (ln[6] == '1') ? 1 : 0;
        } else if (cur < 0 && llen > 7 && s_empieza(ln, "TOTAL: ")) {
            tmp_tot = s_parse_u32(ln + 7, llen - 7);
        } else if (cur >= 0) {
            if (llen > 7 && s_empieza(ln, "TITLE: "))
                copiar_utf8_a_vga(tmp_resultados[cur].title, sizeof(tmp_resultados[cur].title), ln + 7, llen - 7);
            else if (llen > 9 && s_empieza(ln, "AUTHORS: "))
                copiar_utf8_a_vga(tmp_resultados[cur].authors, sizeof(tmp_resultados[cur].authors), ln + 9, llen - 9);
            else if (llen > 6 && s_empieza(ln, "YEAR: "))
                copiar_utf8_a_vga(tmp_resultados[cur].year, sizeof(tmp_resultados[cur].year), ln + 6, llen - 6);
            else if (llen > 7 && s_empieza(ln, "CITES: "))
                copiar_utf8_a_vga(tmp_resultados[cur].cites, sizeof(tmp_resultados[cur].cites), ln + 7, llen - 7);
            else if (llen > 5 && s_empieza(ln, "URL: "))
                copiar_utf8_a_vga(tmp_resultados[cur].url, sizeof(tmp_resultados[cur].url), ln + 5, llen - 5);
            else if (llen > 9 && s_empieza(ln, "SNIPPET: "))
                copiar_utf8_a_vga(tmp_resultados[cur].snippet, sizeof(tmp_resultados[cur].snippet), ln + 9, llen - 9);
            else if (llen > 5 && s_empieza(ln, "APA: "))
                copiar_utf8_a_vga(tmp_resultados[cur].apa, sizeof(tmp_resultados[cur].apa), ln + 5, llen - 5);
            else if (llen > 5 && s_empieza(ln, "RID: "))
                copiar_utf8_a_vga(tmp_resultados[cur].rid, sizeof(tmp_resultados[cur].rid), ln + 5, llen - 5);
            else if (llen > 8 && s_empieza(ln, "HASPDF: "))
                tmp_resultados[cur].haspdf = (ln[8] == '1');
        }

        i = j + 1;
    }

    while (tmp_num > 0 && tmp_resultados[tmp_num - 1].title[0] == '\0') {
        tmp_num--;
    }
    if (tmp_num <= 0) return 0;

    /* Commit atomico para no borrar la pagina anterior si la nueva viene vacia */
    for (int k = 0; k < tmp_num; k++) resultados[k] = tmp_resultados[k];
    num_resultados = tmp_num;
    s_scpy(fuente_actual, tmp_fuente, sizeof(fuente_actual));
    hay_mas_pags = (tmp_more >= 0) ? tmp_more : (tmp_num >= MAX_SCHOLAR_RES ? 1 : 0);
    total_est = tmp_tot;
    return num_resultados;
}

/* ---------- Ejecucion de consulta por TCP/HTTP (con paginacion) ---------- */
static int ejecutar_busqueda(const char *query, int page, const char **err_out) {
    if (page < 1) page = 1;
    if (!net_tiene_ip()) {
        if (net_listo() && net_dhcp(1) == 0) {
            scholar_init();
        } else {
            if (err_out) *err_out = "Sin conexión a Internet. Revisa Red -> NAT (Intel PRO/1000).";
            return -1;
        }
    }

    char q_enc[230];
    vga_a_utf8_url(query, q_enc, sizeof(q_enc));
    if (!q_enc[0]) {
        if (err_out) *err_out = "La consulta está vacía.";
        return -1;
    }

    char pstr[10];
    s_u32_str((uint32_t)page, pstr);

    char ruta[296];
    int p = 0;
    const char *pre = "/search?q=";
    const char *suf = "&n=6&page=";
    for (int i = 0; pre[i]; i++) ruta[p++] = pre[i];
    for (int i = 0; q_enc[i] && p < 270; i++) ruta[p++] = q_enc[i];
    for (int i = 0; suf[i] && p < 285; i++) ruta[p++] = suf[i];
    for (int i = 0; pstr[i] && p < 295; i++) ruta[p++] = pstr[i];
    ruta[p] = '\0';

    int code = 0;
    int n = net_http_get_ex(gw_host, gw_port, ruta, rx_buf, SCHOLAR_RX_SZ, &code, 1);
    if (((n < 0 && n != -5) || (n > 0 && code != 200)) && scholar_respaldo_local() == 0) {
        /* No respondió (o respondió otro programa): reintentar con la pasarela encontrada */
        n = net_http_get_ex(gw_host, gw_port, ruta, rx_buf, SCHOLAR_RX_SZ, &code, 1);
    }
    if (n == -5) {
        if (err_out) *err_out = "Búsqueda cancelada.";
        return -5;
    }
    if (n < 0) {
        if (err_out) *err_out = gw_en_nube ? "No responde la pasarela en la nube. Revisa tu Internet o el servidor." : "La pasarela de tu PC está apagada. En Windows ejecuta Instalar_ArgosOS.bat (carpeta ArgosOS_Windows).";
        return -2;
    }
    if (code != 200) {
        if (err_out) *err_out = "La pasarela devolvió un error HTTP.";
        return -3;
    }

    int count = parsear_respuesta(rx_buf, n);
    if (count <= 0) {
        if (err_out) *err_out = (page > 1) ? "No hay más resultados en la siguiente página."
                                           : "No se encontraron artículos académicos para esa consulta.";
        return 0;
    }

    pagina_actual = page;
    s_scpy(ultima_consulta, query, sizeof(ultima_consulta));
    if (page == 1) audit_registrar(LOG_INFO, kernel_usuario_corto(), "SCHOLAR", query);
    return count;
}

/* ---------- Helpers visuales de la interfaz TUI ---------- */
static void dibujar_envuelto(int x0, int y0, int ancho, int max_lineas, uint8_t color, const char *txt) {
    int len = s_slen(txt);
    int pos = 0;
    for (int l = 0; l < max_lineas && pos < len; l++) {
        while (pos < len && txt[pos] == ' ') pos++;
        if (pos >= len) break;
        int take = len - pos;
        if (take > ancho) {
            take = ancho;
            /* Intentar cortar en el ultimo espacio para no partir palabras */
            if (l < max_lineas - 1) {
                int sp = take;
                while (sp > 10 && txt[pos + sp] != ' ') sp--;
                if (txt[pos + sp] == ' ') take = sp;
            }
        }
        char linea[81];
        int k = 0;
        for (int i = 0; i < take && k < 80; i++) linea[k++] = txt[pos + i];
        if (l == max_lineas - 1 && pos + take < len && k >= 3) {
            linea[k - 3] = '.'; linea[k - 2] = '.'; linea[k - 1] = '.';
        }
        linea[k] = '\0';
        kvga_texto_en(x0, y0 + l, color, linea);
        pos += take;
    }
}

static int popup_texto(const char *titulo, const char *etiqueta, char *buf, int max_len) {
    int len = s_slen(buf);
    int cur = len;
    const int x0 = 10, y0 = 9, ancho = 60, alto = 7;

    while (1) {
        kvga_dibujar_caja(x0, y0, ancho, alto, 0x1F, 0x1B);
        kvga_texto_en(x0 + 3, y0 + 1, 0x1E, titulo);
        kvga_texto_en(x0 + 3, y0 + 3, 0x1F, etiqueta);

        int fx = x0 + 3 + s_slen(etiqueta);
        int fw = (x0 + ancho - 3) - fx;
        if (fw > 42) fw = 42;
        char vacio[45];
        for (int i = 0; i < fw; i++) vacio[i] = ' ';
        vacio[fw] = '\0';
        kvga_texto_en(fx, y0 + 3, 0x0F, vacio);

        int view_start = (cur >= fw) ? (cur - fw + 1) : 0;
        char vis[45];
        int vn = 0;
        for (int i = view_start; i < len && vn < fw; i++) vis[vn++] = buf[i];
        vis[vn] = '\0';
        kvga_texto_en(fx, y0 + 3, 0x0F, vis);

        kvga_texto_en(x0 + 3, y0 + 5, 0x17, "Enter: aceptar  |  ESC: cancelar");
        kset_cursor(fx + (cur - view_start), y0 + 3);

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
                buf[cur++] = (char)ch;
                len++;
            }
        } else if (k >= 32 && k < 0x100 && len < max_len - 1) {
            for (int j = len; j >= cur; j--) buf[j + 1] = buf[j];
            buf[cur++] = (char)k;
            len++;
        }
    }
}

static void construir_doc_cita(const scholar_item_t *it, char *out, int max_len) {
    int p = 0;
    const char *partes[18] = {
        "=== REFERENCIA ACADEMICA (ARGOS SCHOLAR) ===\n",
        "Titulo : ", it->title, "\n",
        "Autores: ", it->authors, "\n",
        "Anio   : ", it->year, " | Citas: ", it->cites, "\n",
        "Fuente : ", fuente_actual, "\n",
        "Enlace : ", it->url, "\n\nCita APA:\n"
    };
    for (int k = 0; k < 18; k++) {
        for (int i = 0; partes[k][i] && p < max_len - 1; i++) out[p++] = partes[k][i];
    }
    for (int i = 0; it->apa[i] && p < max_len - 1; i++) out[p++] = it->apa[i];
    if (p < max_len - 1) out[p++] = '\n';
    out[p] = '\0';
}

static void pantalla_buscando(const char *query) {
    kvga_barra_titulo("ARGOS SCHOLAR - BUSCANDO...");
    kvga_limpiar_area(1, 24, 0x07);
    kvga_dibujar_caja(12, 8, 56, 7, 0x1F, 0x1B);
    kvga_texto_en(15, 10, 0x1E, "Consultando Google Académico vía TCP/IP...");
    kvga_texto_en(15, 11, 0x1F, "Tema    : ");
    dibujar_envuelto(25, 11, 40, 1, 0x1B, query);
    kvga_texto_en(15, 12, 0x17, "Pasarela: ");
    kvga_texto_en(25, 12, 0x17, gw_label);
    kset_cursor(15, 13);
}

/* ---------- Visor interactivo 80x25 de resultados ---------- */
static void scholar_visor(void) {
    int sel = 0;
    char aviso[76];
    aviso[0] = '\0';

    while (1) {
        if (sel >= num_resultados) sel = num_resultados > 0 ? num_resultados - 1 : 0;

        kvga_barra_titulo("ARGOS SCHOLAR - BUSCADOR ACADÉMICO");
        kvga_limpiar_area(1, 24, 0x07);

        /* Fila 1: Resumen de busqueda */
        kvga_texto_en(1, 1, 0x0B, "Tema: ");
        dibujar_envuelto(7, 1, 33, 1, 0x0F, ultima_consulta);
        kvga_texto_en(41, 1, 0x08, "| Fuente: ");
        dibujar_envuelto(51, 1, 28, 1, 0x0A, fuente_actual);

        /* Fila 2: Encabezado de lista con paginacion */
        char pg_s[10], tot_s[14];
        s_u32_str((uint32_t)pagina_actual, pg_s);
        kvga_texto_en(1, 2, 0x0D, "Resultados (Pág ");
        kvga_texto_en(17, 2, 0x0E, pg_s);
        int hx = 17 + s_slen(pg_s);
        kvga_texto_en(hx, 2, 0x0D, ")");
        hx += 2;
        if (total_est > 0) {
            s_u32_str(total_est, tot_s);
            kvga_texto_en(hx, 2, 0x08, "| Total: ~");
            kvga_texto_en(hx + 10, 2, 0x0F, tot_s);
        }
        if (pagina_actual > 1 && hay_mas_pags)
            kvga_texto_en(52, 2, 0x0A, "< Izq: Ant | Der: Sig >");
        else if (hay_mas_pags)
            kvga_texto_en(55, 2, 0x0A, "Der / AvPág: Más >");
        else if (pagina_actual > 1)
            kvga_texto_en(54, 2, 0x0E, "< Izq: Ant (Última)");
        else
            kvga_texto_en(59, 2, 0x08, "(Página única)");

        /* Filas 3..8: Lista de hasta 6 articulos con numeracion global */
        for (int i = 0; i < num_resultados && i < 6; i++) {
            int y = 3 + i;
            uint8_t col = (i == sel) ? 0x30 : 0x07;
            if (i == sel) {
                char fila[81];
                for (int c = 0; c < COLS; c++) fila[c] = ' ';
                fila[COLS] = '\0';
                kvga_texto_en(0, y, 0x30, fila);
            }

            uint32_t gnum = (uint32_t)((pagina_actual - 1) * MAX_SCHOLAR_RES + i + 1);
            char gbuf[8];
            s_u32_str(gnum, gbuf);

            char pref[24];
            int p = 0;
            pref[p++] = (i == sel) ? '>' : ' ';
            pref[p++] = ' ';
            for (int k = 0; gbuf[k] && p < 8; k++) pref[p++] = gbuf[k];
            pref[p++] = '.';
            pref[p++] = ' ';
            pref[p++] = '[';
            for (int k = 0; resultados[i].year[k] && k < 4; k++) pref[p++] = resultados[i].year[k];
            pref[p++] = ']';
            pref[p++] = ' ';
            pref[p] = '\0';

            kvga_texto_en(0, y, (i == sel) ? 0x30 : 0x0E, pref);
            int max_tw = (67 > p) ? (67 - p) : 40;
            dibujar_envuelto(p, y, max_tw, 1, col, resultados[i].title);

            char cbuf[16];
            int cp = 0;
            cbuf[cp++] = '(';
            for (int k = 0; resultados[i].cites[k] && cp < 8; k++) cbuf[cp++] = resultados[i].cites[k];
            const char *csuf = " cit)";
            for (int k = 0; csuf[k] && cp < 15; k++) cbuf[cp++] = csuf[k];
            cbuf[cp] = '\0';
            kvga_texto_en(68, y, (i == sel) ? 0x30 : 0x08, cbuf);
        }

        /* Fila 9: Separador */
        char sep[81];
        for (int c = 0; c < COLS; c++) sep[c] = '-';
        sep[COLS] = '\0';
        kvga_texto_en(0, 9, 0x05, sep);
        kvga_texto_en(2, 9, 0x0D, " Detalle del artículo ");

        /* Filas 10..22: Tarjeta de detalle */
        const scholar_item_t *it = &resultados[sel];
        kvga_texto_en(1, 10, 0x0B, "Título : ");
        dibujar_envuelto(10, 10, 69, 2, 0x0F, it->title);

        kvga_texto_en(1, 12, 0x0B, "Autores: ");
        dibujar_envuelto(10, 12, 69, 1, 0x07, it->authors);

        kvga_texto_en(1, 13, 0x0B, "Año    : ");
        kvga_texto_en(10, 13, 0x0E, it->year);
        kvga_texto_en(17, 13, 0x0B, "| Citas: ");
        kvga_texto_en(26, 13, 0x0A, it->cites);

        kvga_texto_en(1, 15, 0x0B, "Resumen:");
        dibujar_envuelto(10, 15, 69, 3, 0x07, it->snippet);

        kvga_texto_en(1, 18, 0x0B, "Enlace : ");
        if (it->rid[0])
            kvga_texto_en(62, 13, it->haspdf ? 0x0A : 0x08, it->haspdf ? "[PDF disponible]" : "[P: buscar PDF]");
        dibujar_envuelto(10, 18, 69, 2, 0x0B, it->url);

        kvga_texto_en(1, 20, 0x0E, "APA    : ");
        dibujar_envuelto(10, 20, 69, 3, 0x0E, it->apa);

        /* Fila 24: Barra inferior de atajos / aviso */
        char bar[81];
        for (int c = 0; c < COLS; c++) bar[c] = ' ';
        bar[COLS] = '\0';
        kvga_texto_en(0, 24, 0x1F, bar);
        if (aviso[0]) {
            kvga_texto_en(1, 24, 0x1E, aviso);
            aviso[0] = '\0';
        } else {
            kvga_texto_en(1, 24, 0x1F, "Izq/Der: Págs | P: Leer PDF | A: Bajar PDF | G: Guardar | C: APA | N | ESC");
        }
        kset_cursor(0, 3 + sel);

        int k = teclado_getkey();
        if (k == KEY_ESC || k == 'q' || k == 'Q') {
            break;
        } else if (k == KEY_UP) {
            sel = (sel + num_resultados - 1) % num_resultados;
        } else if (k == KEY_DOWN) {
            sel = (sel + 1) % num_resultados;
        } else if (k == KEY_RIGHT || k == KEY_PGDN || k == '>' || k == '.') {
            if (!hay_mas_pags) {
                s_scpy(aviso, "Ya estás en la última página de resultados.", sizeof(aviso));
            } else {
                pantalla_buscando(ultima_consulta);
                const char *err = 0;
                int r = ejecutar_busqueda(ultima_consulta, pagina_actual + 1, &err);
                if (r > 0) sel = 0;
                else if (r != -5) s_scpy(aviso, err ? err : "No hay más resultados.", sizeof(aviso));
            }
        } else if (k == KEY_LEFT || k == KEY_PGUP || k == '<' || k == ',') {
            if (pagina_actual <= 1) {
                s_scpy(aviso, "Ya estás en la página 1.", sizeof(aviso));
            } else {
                pantalla_buscando(ultima_consulta);
                const char *err = 0;
                int r = ejecutar_busqueda(ultima_consulta, pagina_actual - 1, &err);
                if (r > 0) sel = 0;
                else if (r != -5) s_scpy(aviso, err ? err : "No se pudo cargar la página anterior.", sizeof(aviso));
            }
        } else if (k >= '1' && k <= '6') {
            int idx = k - '1';
            if (idx < num_resultados) sel = idx;
        } else if (k == 'c' || k == 'C' || k == KEY_CTRL_C) {
            clip_copiar(it->apa, s_slen(it->apa));
            s_scpy(aviso, "Cita APA copiada al portapapeles (usa Ctrl+V en consola o edit)", sizeof(aviso));
        } else if (k == 'g' || k == 'G' || k == KEY_ENTER) {
            uint32_t gnum = (uint32_t)((pagina_actual - 1) * MAX_SCHOLAR_RES + sel + 1);
            char gbuf[8];
            s_u32_str(gnum, gbuf);
            char fname[33];
            int fp = 0;
            const char *fpre = "cita_";
            const char *fsuf = ".txt";
            for (int i = 0; fpre[i]; i++) fname[fp++] = fpre[i];
            for (int i = 0; gbuf[i] && fp < 24; i++) fname[fp++] = gbuf[i];
            for (int i = 0; fsuf[i] && fp < 31; i++) fname[fp++] = fsuf[i];
            fname[fp] = '\0';

            if (popup_texto("Guardar referencia en TIC340FS", "Archivo: ", fname, 32)) {
                char doc[1536];
                construir_doc_cita(it, doc, sizeof(doc));
                const char *err = 0;
                if (fs_guardar_silencioso(fname, doc, &err) == 0) {
                    int p = 0;
                    const char *m1 = "Guardado '";
                    const char *m2 = "' en RAM (ejecuta 'save' para disco)";
                    for (int i = 0; m1[i] && p < 74; i++) aviso[p++] = m1[i];
                    for (int i = 0; fname[i] && p < 74; i++) aviso[p++] = fname[i];
                    for (int i = 0; m2[i] && p < 74; i++) aviso[p++] = m2[i];
                    aviso[p] = '\0';
                } else {
                    s_scpy(aviso, err ? err : "Error al guardar cita", sizeof(aviso));
                }
            }
        } else if (k == 'a' || k == 'A') {
            /* Mejora 9: el PDF se baja en segundo plano a /Descargas */
            if (!it->rid[0]) {
                s_scpy(aviso, "Este resultado no tiene enlace al artículo.", sizeof(aviso));
            } else {
                const char *err = 0;
                int r = descargas_encolar(DESC_PDF, 1, it->rid, it->title, &err);
                if (r == 0) s_scpy(aviso, "PDF en la cola de descargas: sigue buscando, avisará al terminar.", sizeof(aviso));
                else if (r < 0) s_scpy(aviso, err ? err : "No se pudo agregar a la cola.", sizeof(aviso));
            }
        } else if (k == 'p' || k == 'P') {
            /* Modulo 10: descargar el PDF del artículo y leerlo en la consola */
            if (!it->rid[0]) {
                s_scpy(aviso, "Este resultado no tiene enlace al artículo.", sizeof(aviso));
            } else {
                navegador_leer_id(it->rid, 1);
            }
        } else if (k == 'n' || k == 'N') {
            char nueva_q[96];
            nueva_q[0] = '\0';
            if (popup_texto("Nueva búsqueda en Google Académico", "Tema: ", nueva_q, 90) && nueva_q[0]) {
                pantalla_buscando(nueva_q);
                const char *err = 0;
                int r = ejecutar_busqueda(nueva_q, 1, &err);
                if (r > 0) {
                    sel = 0;
                } else if (r != -5) {
                    s_scpy(aviso, err ? err : "Sin resultados para la nueva búsqueda", sizeof(aviso));
                }
            }
        }
    }

    kclear();
}

/* ---------- Comando principal: scholar ---------- */
static void cmd_scholar_status(void) {
    kset_color(0x0D); kprint("=== Estado de ARGOS Scholar (Módulo 6) ===\n");
    kset_color(0x0B); kprint("  Pasarela : ");
    kset_color(0x0F); kprint(gw_label); kprint("\n");
    kset_color(0x0B); kprint("  Red OS   : ");
    if (!net_tiene_ip() && net_listo()) {
        if (net_dhcp(1) == 0) scholar_init();
    }
    if (!net_tiene_ip()) {
        kset_color(0x0C); kprint("Sin IP (ejecuta 'net dhcp' o revisa Intel PRO/1000 en VirtualBox)\n");
        kset_color(0x07);
        return;
    }
    kset_color(0x0A); kprint("IP "); net_imprimir_ip(net_mi_ip()); kprint("\n");

    kset_color(0x0B); kprint("  Conexión : ");
    kset_color(0x07); kprint("Probando /health...\n");
    if (scholar_probar_salud() == 0) {
        kset_color(0x0A); kprint("  Estado   : EN LÍNEA - Pasarela lista en "); kprint(gw_label); kprint("\n");
    } else {
        kset_color(0x0C); kprint("  Estado   : SIN RESPUESTA\n");
        kset_color(0x07);
        if (gw_en_nube) {
            kprint("  La pasarela en la nube no responde. Revisa que el servidor esté encendido.\n");
        } else {
            kprint("  La pasarela de tu PC está apagada. En Windows ejecuta una vez:\n");
            kprint("    Instalar_ArgosOS.bat  (carpeta ArgosOS_Windows)\n");
        }
        kprint("  Para usar otra pasarela: scholar gw <ip:puerto | dominio | auto>\n");
    }
    kset_color(0x07);
}

static void cmd_scholar_gw(const char *arg) {
    while (*arg == ' ') arg++;
    if (!*arg) {
        kprint("Pasarela actual: "); kprint(gw_label);
        kprint(gw_en_nube ? "  (en la nube)\n" : "  (local, en tu PC)\n");
        kprint("Uso: scholar gw <ip[:puerto]> | <dominio[:puerto]> | auto\n");
        kprint("  ej: scholar gw 10.0.2.2:47810    scholar gw 129.146.10.20\n");
        return;
    }
    const char *err = 0;
    if (scholar_configurar_pasarela(arg, &err) != 0) {
        kset_color(0x0C); kprint("Error: "); kprint(err); kprint("\n"); kset_color(0x07);
        return;
    }
    kprint("Pasarela actualizada a: "); kprint(gw_label); kprint("\n");
    if (err) {
        kset_color(0x0E); kprint("Aviso: no se guardó para el próximo arranque ("); kprint(err); kprint(")\n");
        kset_color(0x07);
    } else {
        kprint("Guardada en pasarela.cfg (se usará al volver a arrancar).\n");
    }
}

void scholar_cmd(const char *args) {
    while (*args == ' ') args++;
    if (!*args) {
        kset_color(0x0D); kprint("=== ARGOS Scholar - Buscador Académico ===\n");
        kset_color(0x07);
        kprint("  scholar <tema>          : Busca artículos en Google Académico\n");
        kprint("  scholar status          : Verifica la conexión con la pasarela\n");
        kprint("  scholar gw <host|auto>   : Configura y guarda la pasarela (actual: ");
        kprint(gw_label); kprint(")\n");
        kset_color(0x08);
        kprint("  Ejemplo: scholar sistemas operativos paginación\n");
        kset_color(0x07);
        return;
    }

    if (s_igual(args, "status")) {
        cmd_scholar_status();
        return;
    }
    if (s_empieza(args, "gw") && (args[2] == '\0' || args[2] == ' ')) {
        cmd_scholar_gw(args + 2);
        return;
    }

    pantalla_buscando(args);
    const char *err = 0;
    int r = ejecutar_busqueda(args, 1, &err);
    if (r > 0) {
        scholar_visor();
        kset_color(0x0A); kprint("ARGOS Scholar: ");
        kset_color(0x07); kprint("sesión finalizada (última búsqueda: \"");
        kprint(ultima_consulta); kprint("\").\n");
    } else {
        kclear();
        kset_color(0x0C); kprint("ARGOS Scholar - Error: ");
        kset_color(0x07); kprint(err ? err : "No se pudieron obtener resultados.");
        kprint("\n");
        kset_color(0x08);
        kprint("  Verifica con 'scholar status' y asegúrate de tener corriendo:\n");
        kprint("  python argos_scholar_gateway.py\n");
        kset_color(0x07);
    }
}

int scholar_probar_salud(void) {
    if (!net_tiene_ip() && net_listo()) {
        if (net_dhcp(1) == 0) scholar_init();
    }
    if (!net_tiene_ip()) return -1;
    if (es_pasarela_argos(gw_host, gw_port)) return 0;
    return (scholar_respaldo_local() == 0) ? 0 : -2;
}

void scholar_abrir_desde_menu(void) {
    char tema[96];
    s_scpy(tema, ultima_consulta, sizeof(tema));
    if (!popup_texto("Buscador Google Académico", "Tema: ", tema, 90) || !tema[0]) {
        return;
    }
    pantalla_buscando(tema);
    const char *err = 0;
    int r = ejecutar_busqueda(tema, 1, &err);
    if (r > 0) {
        scholar_visor();
    } else {
        kvga_barra_titulo("ARGOS SCHOLAR - AVISO");
        kvga_limpiar_area(1, 24, 0x07);
        kvga_dibujar_caja(8, 8, 64, 9, 0x1F, 0x1C);
        kvga_texto_en(11, 10, 0x1E, "No se pudo completar la búsqueda:");
        dibujar_envuelto(11, 11, 58, 2, 0x1F, err ? err : "Sin resultados.");
        kvga_texto_en(11, 14, 0x17, gw_en_nube ? "Revisa tu Internet o intenta de nuevo en unos segundos." : "Prueba con otras palabras o intenta de nuevo.");
        kvga_texto_en(11, 15, 0x1B, "Pulsa cualquier tecla para volver al Menú Principal...");
        kset_cursor(11, 15);
        teclado_getkey();
    }
}
