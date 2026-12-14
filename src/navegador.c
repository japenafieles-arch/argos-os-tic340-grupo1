/*
 * Modulo 10: Navegador web de texto y lector de PDF (consola 80x25)
 *  - ARGOS no tiene HTTPS ni entiende HTML o PDF. La pasarela descarga la
 *    página, saca solo el texto, lo corta en líneas de 78 columnas y lo manda
 *    por "pantallas" de 20 líneas (rutas /web/search y /web/read).
 *  - Los enlaces llegan como [n] dentro del texto y una lista "LINK: n ID".
 *    El ID es un código corto (10 letras) que la pasarela traduce a la
 *    dirección real; así ARGOS nunca guarda direcciones largas.
 *  - Teclas del lector: AvPág/Espacio (siguiente), RePág (anterior),
 *    Inicio/Fin, L (abrir enlace por número), B (volver), D (escribir
 *    dirección), G (guardar el texto en un archivo), ESC (salir).
 *  - Google Académico usa navegador_leer_id(..., pdf=1) para leer el PDF.
 */
#include <stdint.h>
#include "navegador.h"
#include "net.h"
#include "scholar.h"
#include "teclado.h"
#include "fs.h"
#include "descargas.h"

#define COLS         80
#define NAV_LINEAS   20      /* líneas de texto por pantalla (igual que la pasarela) */
#define NAV_RX_SZ    16384
#define NAV_MAX_RES  8
#define NAV_MAX_LINK 40
#define NAV_HIST     12      /* cuántas páginas recuerda la tecla B (volver) */

extern void kclear(void);
extern void kvga_texto_en(int x, int y, uint8_t color, const char *s);
extern void kvga_put_cell(int x, int y, uint8_t ch, uint8_t color);
extern void kvga_dibujar_caja(int x0, int y0, int ancho, int alto, uint8_t fondo, uint8_t borde);
extern void kvga_barra_titulo(const char *t);
extern void kvga_limpiar_area(int y_ini, int y_fin, uint8_t color);
extern void kset_cursor(int x, int y);
extern void kprint(const char *s);

/* ---------- Datos ---------- */
typedef struct {
    char titulo[100];
    char url[72];
    char id[12];
    char resumen[232];
} nav_res_t;

typedef struct {            /* una entrada del historial (para la tecla B) */
    char id[12];
    int  pantalla;
    int  pdf;
} nav_hist_t;

static char      rx[NAV_RX_SZ];
static nav_res_t res[NAV_MAX_RES];
static int       num_res = 0, res_pag = 1, res_mas = 0, res_total = 0;
static char      res_fuente[32] = "";
static char      ultima_busqueda[96] = "";

/* Pantalla actual del lector */
static char      doc_titulo[80] = "";
static char      doc_tipo[8] = "WEB";
static char      doc_url[72] = "";
static char      doc_self[12] = "";
static int       doc_pag = 1, doc_pags = 1;
static char      doc_lin[NAV_LINEAS][COLS];
static int       doc_nlin = 0;
static int       link_num[NAV_MAX_LINK];
static char      link_id[NAV_MAX_LINK][12];
static int       num_links = 0;

static nav_hist_t hist[NAV_HIST];
static int        num_hist = 0;

/* ---------- Utilidades de texto ---------- */
static int n_len(const char *s) { int n = 0; while (s[n]) n++; return n; }

static int n_empieza(const char *s, const char *p) {
    while (*p) { if (*s++ != *p++) return 0; }
    return 1;
}

static void n_cpy(char *d, const char *s, int max) {
    int i = 0;
    while (i < max - 1 && s && s[i]) { d[i] = s[i]; i++; }
    d[i] = '\0';
}

static void n_num(uint32_t v, char *out) {
    char t[12]; int n = 0;
    do { t[n++] = (char)('0' + v % 10u); v /= 10u; } while (v);
    for (int i = 0; i < n; i++) out[i] = t[n - 1 - i];
    out[n] = '\0';
}

static int n_atoi(const char *s, int len) {
    int v = 0;
    for (int i = 0; i < len && s[i] >= '0' && s[i] <= '9'; i++) v = v * 10 + (s[i] - '0');
    return v;
}

/* UTF-8 de la pasarela -> glifos VGA de ARGOS (letras del español) */
static uint8_t utf8_a_vga(uint8_t a, uint8_t b) {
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
            case 0xBF: return 0xA8; case 0xA1: return 0xAD; case 0xBA: return 0xA7; case 0xB0: return 0xF8;
        }
    }
    return '?';
}

static void copiar_vga(char *dst, int max, const char *src, int len) {
    int o = 0;
    for (int i = 0; i < len && o < max - 1; ) {
        uint8_t c = (uint8_t)src[i];
        if ((c == 0xC3 || c == 0xC2) && i + 1 < len) { dst[o++] = (char)utf8_a_vga(c, (uint8_t)src[i + 1]); i += 2; }
        else if (c >= 0x80) { i++; while (i < len && ((uint8_t)src[i] & 0xC0) == 0x80) i++; dst[o++] = '?'; }
        else if (c >= 32) { dst[o++] = (char)c; i++; }
        else i++;
    }
    dst[o] = '\0';
}

/* Mejora 9: la cola de descargas guarda el texto igual que la tecla G */
void navegador_copiar_vga(char *dst, int max, const char *src, int len) {
    copiar_vga(dst, max, src, len);
}

/* Mejora 9: la cola también necesita pasar direcciones a %XX */
void navegador_a_url(const char *in, char *out, int max);

/* Texto de ARGOS (glifos VGA) -> URL con %XX en UTF-8 */
static void pct(char *out, int *p, int max, uint8_t c) {
    const char *h = "0123456789ABCDEF";
    if (*p + 3 >= max) return;
    out[(*p)++] = '%'; out[(*p)++] = h[c >> 4]; out[(*p)++] = h[c & 15];
}

static void a_url(const char *in, char *out, int max) {
    static const uint8_t vga[14] = { 0xA0,0x82,0xA1,0xA2,0xA3,0xA4,0x81,0x9B,0x90,0x9C,0x9D,0x9E,0xA5,0x9A };
    static const uint8_t u8[14]  = { 0xA1,0xA9,0xAD,0xB3,0xBA,0xB1,0xBC,0x81,0x89,0x8D,0x93,0x9A,0x91,0x9C };
    int p = 0;
    for (int i = 0; in[i] && p < max - 7; i++) {
        uint8_t c = (uint8_t)in[i];
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
            c == '-' || c == '_' || c == '.' || c == '~') out[p++] = (char)c;
        else if (c == ' ') out[p++] = '+';
        else if (c < 0x80) pct(out, &p, max, c);
        else for (int k = 0; k < 14; k++) if (vga[k] == c) { pct(out, &p, max, 0xC3); pct(out, &p, max, u8[k]); break; }
    }
    out[p] = '\0';
}

void navegador_a_url(const char *in, char *out, int max) { a_url(in, out, max); }

/* ---------- Pedido HTTP a la pasarela ---------- */
/* Devuelve el inicio del cuerpo dentro de rx (o -1) y deja en *fin su largo total */
static int pedir(const char *ruta, int *fin) {
    int code = 0;
    int n = net_http_get_ex(scholar_gateway_host(), scholar_gateway_port(), ruta, rx, NAV_RX_SZ - 1, &code, 1);
    if (n < 0 && n != -5 && scholar_respaldo_local() == 0)
        n = net_http_get_ex(scholar_gateway_host(), scholar_gateway_port(), ruta, rx, NAV_RX_SZ - 1, &code, 1);
    if (n == -5) return -5;
    if (n <= 0 || code != 200) return -1;
    rx[n] = '\0';
    for (int i = 0; i + 3 < n; i++)
        if (rx[i] == '\r' && rx[i + 1] == '\n' && rx[i + 2] == '\r' && rx[i + 3] == '\n') { *fin = n; return i + 4; }
    return -1;
}

static void barra_abajo(const char *t, uint8_t color) {
    char v[81];
    for (int i = 0; i < COLS; i++) v[i] = ' ';
    v[COLS] = '\0';
    kvga_texto_en(0, 24, color, v);
    kvga_texto_en(1, 24, color, t);
}

/* Caja para escribir texto (búsqueda, dirección, número de enlace, archivo) */
static int pedir_texto(const char *titulo, const char *etiqueta, char *buf, int max) {
    int len = n_len(buf);
    const int x0 = 8, y0 = 9, ancho = 64;
    while (1) {
        kvga_dibujar_caja(x0, y0, ancho, 7, 0x1F, 0x1B);
        kvga_texto_en(x0 + 3, y0 + 1, 0x1E, titulo);
        kvga_texto_en(x0 + 3, y0 + 3, 0x1F, etiqueta);
        int fx = x0 + 3 + n_len(etiqueta);
        int fw = x0 + ancho - 3 - fx;
        char vis[64];
        int ini = len >= fw ? len - fw + 1 : 0, k = 0;
        for (int i = 0; i < fw && k < 63; i++) vis[k++] = ' ';
        vis[k] = '\0';
        kvga_texto_en(fx, y0 + 3, 0x0F, vis);
        k = 0;
        for (int i = ini; i < len && k < fw && k < 63; i++) vis[k++] = buf[i];
        vis[k] = '\0';
        kvga_texto_en(fx, y0 + 3, 0x0F, vis);
        kvga_texto_en(x0 + 3, y0 + 5, 0x17, "Enter: aceptar  |  ESC: cancelar");
        kset_cursor(fx + (len - ini), y0 + 3);
        int c = teclado_getkey();
        if (c == KEY_ESC) return 0;
        if (c == KEY_ENTER) { buf[len] = '\0'; return len > 0; }
        if (c == KEY_BS) { if (len > 0) buf[--len] = '\0'; }
        else if (c >= 32 && c < 0x100 && len < max - 1) { buf[len++] = (char)c; buf[len] = '\0'; }
    }
}

/* ==================== LECTOR (una pantalla de texto) ==================== */

/* Pide a la pasarela la pantalla "pant" del documento "id". 0 = bien */
static int cargar_pantalla(const char *id, const char *url_escrita, int pant, int pdf) {
    char ruta[320], tmp[240], num[12];
    int p = 0;
    /* Depuración: si la pasarela no mandó el identificador de la página
     * y tampoco hay dirección escrita, antes se leía un puntero nulo y el
     * sistema se detenía con "Fallo de página". Ahora solo falla la carga. */
    if ((!id || !id[0]) && !url_escrita) return -1;
    const char *base = "/web/read?";
    for (int i = 0; base[i]; i++) ruta[p++] = base[i];
    if (id && id[0]) {
        const char *a = "id=";
        for (int i = 0; a[i]; i++) ruta[p++] = a[i];
        for (int i = 0; id[i] && p < 40; i++) ruta[p++] = id[i];
    } else {
        const char *a = "url=";
        for (int i = 0; a[i]; i++) ruta[p++] = a[i];
        a_url(url_escrita, tmp, sizeof(tmp));
        for (int i = 0; tmp[i] && p < 290; i++) ruta[p++] = tmp[i];
    }
    const char *b = "&p=";
    for (int i = 0; b[i]; i++) ruta[p++] = b[i];
    n_num((uint32_t)pant, num);
    for (int i = 0; num[i]; i++) ruta[p++] = num[i];
    if (pdf) { const char *c = "&pdf=1"; for (int i = 0; c[i]; i++) ruta[p++] = c[i]; }
    ruta[p] = '\0';

    int fin = 0;
    int ini = pedir(ruta, &fin);
    if (ini < 0) return ini;

    doc_nlin = 0; num_links = 0;
    int en_texto = 0;
    int i = ini;
    while (i < fin) {
        int j = i;
        while (j < fin && rx[j] != '\n') j++;
        int l = j - i;
        if (l > 0 && rx[i + l - 1] == '\r') l--;
        const char *ln = rx + i;
        i = j + 1;
        if (l == 3 && ln[0] == 'E' && ln[1] == 'N' && ln[2] == 'D') break;
        if (en_texto) {
            if (doc_nlin < NAV_LINEAS) copiar_vga(doc_lin[doc_nlin++], COLS - 1, ln, l);
            continue;
        }
        if (l == 4 && n_empieza(ln, "TEXT")) en_texto = 1;
        else if (n_empieza(ln, "TITLE: ")) copiar_vga(doc_titulo, sizeof(doc_titulo), ln + 7, l - 7);
        else if (n_empieza(ln, "KIND: ")) copiar_vga(doc_tipo, sizeof(doc_tipo), ln + 6, l - 6);
        else if (n_empieza(ln, "URL: ")) copiar_vga(doc_url, sizeof(doc_url), ln + 5, l - 5);
        else if (n_empieza(ln, "SELF: ")) copiar_vga(doc_self, sizeof(doc_self), ln + 6, l - 6);
        else if (n_empieza(ln, "PAGES: ")) doc_pags = n_atoi(ln + 7, l - 7);
        else if (n_empieza(ln, "PAGE: ")) doc_pag = n_atoi(ln + 6, l - 6);
        else if (n_empieza(ln, "LINK: ") && num_links < NAV_MAX_LINK) {
            /* "LINK: 12 abcdef0123" */
            int k = 6, v = 0;
            while (k < l && ln[k] >= '0' && ln[k] <= '9') v = v * 10 + (ln[k++] - '0');
            while (k < l && ln[k] == ' ') k++;
            link_num[num_links] = v;
            copiar_vga(link_id[num_links], 12, ln + k, l - k);
            num_links++;
        }
    }
    if (doc_pags < 1) doc_pags = 1;
    return 0;
}

/* Dibuja una línea resaltando los enlaces [n] en celeste */
static void dibujar_linea(int y, const char *s) {
    int en_link = 0;
    for (int x = 0; s[x] && x < COLS - 2; x++) {
        char c = s[x];
        if (c == '[' && s[x + 1] >= '0' && s[x + 1] <= '9') en_link = 1;
        kvga_put_cell(x + 1, y, (uint8_t)c, en_link ? 0x0B : 0x07);
        if (c == ']') en_link = 0;
    }
}

static void dibujar_lector(const char *aviso) {
    char t[84];
    int p = 0;
    const char *pre = (doc_tipo[0] == 'P') ? "ARGOS - LECTOR PDF: " : "ARGOS - NAVEGADOR: ";
    for (int i = 0; pre[i] && p < 79; i++) t[p++] = pre[i];
    for (int i = 0; doc_titulo[i] && p < 66; i++) t[p++] = doc_titulo[i];   /* sin tapar el reloj */
    t[p] = '\0';
    kvga_barra_titulo(t);
    kvga_limpiar_area(1, 24, 0x07);

    /* Fila 1: dirección y número de pantalla */
    kvga_texto_en(1, 1, 0x08, doc_url);
    char pg[32], n1[12], n2[12];
    n_num((uint32_t)doc_pag, n1); n_num((uint32_t)doc_pags, n2);
    p = 0;
    const char *a = "Pantalla ";
    for (int i = 0; a[i]; i++) pg[p++] = a[i];
    for (int i = 0; n1[i]; i++) pg[p++] = n1[i];
    pg[p++] = '/';
    for (int i = 0; n2[i]; i++) pg[p++] = n2[i];
    pg[p] = '\0';
    kvga_texto_en(79 - p, 1, 0x0E, pg);

    /* Filas 3..22: texto */
    for (int l = 0; l < doc_nlin; l++) dibujar_linea(3 + l, doc_lin[l]);

    /* Barra de progreso en la fila 23 */
    int lleno = (doc_pags > 0) ? (doc_pag * 78) / doc_pags : 78;
    for (int x = 0; x < 78; x++) kvga_put_cell(x + 1, 23, x < lleno ? 0xDB : 0xB0, 0x08);

    if (aviso && aviso[0]) barra_abajo(aviso, 0x1E);
    else barra_abajo("AvPág/RePág | L: Enlace | B: Atrás | D: Ir a | G: Guardar | A: Descargar | ESC", 0x1F);
    kset_cursor(0, 24);
}

static void hist_guardar(void) {
    if (!doc_self[0] || doc_self[0] == '-') return;
    if (num_hist == NAV_HIST) {                     /* se olvida la más antigua */
        for (int i = 1; i < NAV_HIST; i++) hist[i - 1] = hist[i];
        num_hist--;
    }
    n_cpy(hist[num_hist].id, doc_self, 12);
    hist[num_hist].pantalla = doc_pag;
    hist[num_hist].pdf = 0;
    num_hist++;
}

/* Guarda en un archivo el texto desde la pantalla actual (máx. 16 KB; Mejora 6) */
static void guardar_texto(char *aviso) {
    char nombre[33] = "pagina.txt";
    if (doc_tipo[0] == 'P') n_cpy(nombre, "documento.txt", sizeof(nombre));
    if (!pedir_texto("Guardar el texto en un archivo (hasta 16 KB)", "Archivo: ", nombre, 32)) return;
    static char buf[16384];
    int p = 0;
    int orig = doc_pag, pant = doc_pag, cambio = 0;
    char id[12];
    n_cpy(id, doc_self, sizeof(id));
    /* Encabezado con el título y la dirección */
    for (int i = 0; doc_titulo[i] && p < 200; i++) buf[p++] = doc_titulo[i];
    buf[p++] = '\n';
    for (int i = 0; doc_url[i] && p < 300; i++) buf[p++] = doc_url[i];
    buf[p++] = '\n'; buf[p++] = '\n';
    /* Se juntan pantallas desde la actual hasta llenar el archivo */
    while (pant <= doc_pags) {
        if (pant != orig) {
            if (cargar_pantalla(id, 0, pant, 0) != 0) break;
            cambio = 1;
        }
        int cabe = 1;
        for (int l = 0; l < doc_nlin; l++) {
            int ll = n_len(doc_lin[l]);
            if (p + ll + 2 >= (int)sizeof(buf) - 1) { cabe = 0; break; }
            for (int i = 0; i < ll; i++) buf[p++] = doc_lin[l][i];
            buf[p++] = '\n';
        }
        if (!cabe) break;
        pant++;
    }
    buf[p] = '\0';
    if (cambio) cargar_pantalla(id, 0, orig, 0);   /* volver a la pantalla que se leía */
    const char *err = 0;
    if (fs_guardar_silencioso(nombre, buf, &err) == 0) {
        n_cpy(aviso, "Texto guardado. Usa 'Guardar mis cambios' para llevarlo al disco.", 76);
    } else {
        n_cpy(aviso, err ? err : "No se pudo guardar el archivo.", 76);
    }
}

/* Lector: muestra un documento y atiende las teclas. id o url_escrita. */
static void lector(const char *id, const char *url_escrita, int pdf) {
    char aviso[80] = "";
    kvga_barra_titulo(pdf ? "ARGOS - LECTOR PDF" : "ARGOS - NAVEGADOR");
    kvga_limpiar_area(1, 24, 0x07);
    kvga_texto_en(3, 10, 0x0E, pdf ? "Descargando el PDF y pasándolo a texto..." : "Abriendo la página...");
    kvga_texto_en(3, 12, 0x08, "Puede tardar unos segundos. ESC para cancelar.");
    int r = cargar_pantalla(id, url_escrita, 1, pdf);
    if (r != 0) {
        if (r == -5) return;
        barra_abajo("No responde la pasarela. Revisa Internet -> 6. Pulsa una tecla.", 0x1E);
        teclado_getkey();
        return;
    }
    num_hist = 0;

    while (1) {
        dibujar_lector(aviso);
        aviso[0] = '\0';
        int k = teclado_getkey();
        int ir = 0;            /* pantalla a cargar (0 = ninguna) */
        if (k == KEY_ESC || k == 'q' || k == 'Q') break;
        else if (k == KEY_PGDN || k == ' ' || k == KEY_DOWN || k == KEY_RIGHT) {
            if (doc_pag < doc_pags) ir = doc_pag + 1; else n_cpy(aviso, "Fin del documento.", 76);
        } else if (k == KEY_PGUP || k == KEY_UP || k == KEY_LEFT) {
            if (doc_pag > 1) ir = doc_pag - 1; else n_cpy(aviso, "Ya estás al inicio.", 76);
        } else if (k == KEY_HOME) ir = 1;
        else if (k == KEY_END) ir = doc_pags;
        else if (k == 'l' || k == 'L') {
            char num[8] = "";
            if (num_links == 0) { n_cpy(aviso, "Esta pantalla no tiene enlaces [n].", 76); continue; }
            if (!pedir_texto("Abrir un enlace de esta pantalla", "Número del enlace: ", num, 6)) continue;
            int v = n_atoi(num, n_len(num)), idx = -1;
            for (int i = 0; i < num_links; i++) if (link_num[i] == v) idx = i;
            if (idx < 0) { n_cpy(aviso, "Ese número no está en esta pantalla.", 76); continue; }
            char nid[12];
            n_cpy(nid, link_id[idx], sizeof(nid));
            hist_guardar();
            barra_abajo("Abriendo enlace...", 0x1E);
            if (cargar_pantalla(nid, 0, 1, 0) != 0) n_cpy(aviso, "No se pudo abrir el enlace.", 76);
            continue;
        } else if (k == 'b' || k == 'B' || k == KEY_BS) {
            if (num_hist == 0) { n_cpy(aviso, "No hay páginas anteriores. ESC para salir.", 76); continue; }
            num_hist--;
            barra_abajo("Volviendo...", 0x1E);
            if (cargar_pantalla(hist[num_hist].id, 0, hist[num_hist].pantalla, 0) != 0)
                n_cpy(aviso, "No se pudo volver a la página anterior.", 76);
            continue;
        } else if (k == 'd' || k == 'D') {
            char dir[200] = "";
            if (!pedir_texto("Ir a una dirección (ej: es.wikipedia.org/wiki/Linux)", "Dirección: ", dir, 190)) continue;
            hist_guardar();
            barra_abajo("Abriendo la dirección...", 0x1E);
            if (cargar_pantalla(0, dir, 1, 0) != 0) n_cpy(aviso, "No se pudo abrir esa dirección.", 76);
            continue;
        } else if (k == 'g' || k == 'G') {
            guardar_texto(aviso);
            continue;
        } else if (k == 'a' || k == 'A') {
            /* Mejora 9: la página completa se baja en segundo plano */
            const char *err = 0;
            int r = descargas_encolar(pdf ? DESC_PDF : DESC_WEB, 1, doc_self, doc_titulo, &err);
            if (r == 0) n_cpy(aviso, "En la cola de descargas. Sigue leyendo; avisará al terminar.", 76);
            else if (r < 0) n_cpy(aviso, err ? err : "No se pudo agregar a la cola.", 76);
            continue;
        }
        if (ir) {
            char id_act[12];
            n_cpy(id_act, doc_self, sizeof(id_act));
            barra_abajo("Cargando...", 0x1E);
            if (cargar_pantalla(id_act, 0, ir, 0) != 0) n_cpy(aviso, "No se pudo cargar esa pantalla.", 76);
        }
    }
}

/* Para Google Académico: leer el artículo (pdf=1 busca su PDF) */
int navegador_leer_id(const char *id, int pdf) {
    if (!id || !id[0]) return -1;
    lector(id, 0, pdf);
    kclear();
    return 0;
}

/* ==================== RESULTADOS DE BÚSQUEDA ==================== */

static int buscar(const char *q, int pag) {
    char ruta[300], qe[240], num[8];
    a_url(q, qe, sizeof(qe));
    int p = 0;
    const char *a = "/web/search?q=";
    for (int i = 0; a[i]; i++) ruta[p++] = a[i];
    for (int i = 0; qe[i] && p < 285; i++) ruta[p++] = qe[i];
    const char *b = "&page=";
    for (int i = 0; b[i]; i++) ruta[p++] = b[i];
    n_num((uint32_t)pag, num);
    for (int i = 0; num[i]; i++) ruta[p++] = num[i];
    ruta[p] = '\0';

    int fin = 0, ini = pedir(ruta, &fin);
    if (ini < 0) return ini;
    num_res = 0; res_mas = 0; res_total = 0;
    int cur = -1, i = ini;
    while (i < fin) {
        int j = i;
        while (j < fin && rx[j] != '\n') j++;
        int l = j - i;
        if (l > 0 && rx[i + l - 1] == '\r') l--;
        const char *ln = rx + i;
        i = j + 1;
        if (l == 3 && ln[0] == 'E' && ln[1] == 'N' && ln[2] == 'D') break;
        if (l == 3 && ln[0] == '-' && ln[1] == '-' && ln[2] == '-') {
            cur = num_res < NAV_MAX_RES ? num_res++ : -1;
            if (cur >= 0) { res[cur].titulo[0] = res[cur].url[0] = res[cur].id[0] = res[cur].resumen[0] = '\0'; }
        } else if (cur < 0) {
            if (n_empieza(ln, "SOURCE: ")) copiar_vga(res_fuente, sizeof(res_fuente), ln + 8, l - 8);
            else if (n_empieza(ln, "MORE: ")) res_mas = (ln[6] == '1');
            else if (n_empieza(ln, "TOTAL: ")) res_total = n_atoi(ln + 7, l - 7);
        } else {
            if (n_empieza(ln, "TITLE: ")) copiar_vga(res[cur].titulo, sizeof(res[cur].titulo), ln + 7, l - 7);
            else if (n_empieza(ln, "URL: ")) copiar_vga(res[cur].url, sizeof(res[cur].url), ln + 5, l - 5);
            else if (n_empieza(ln, "ID: ")) copiar_vga(res[cur].id, sizeof(res[cur].id), ln + 4, l - 4);
            else if (n_empieza(ln, "SNIPPET: ")) copiar_vga(res[cur].resumen, sizeof(res[cur].resumen), ln + 9, l - 9);
        }
    }
    res_pag = pag;
    n_cpy(ultima_busqueda, q, sizeof(ultima_busqueda));
    return num_res;
}

static void texto_cortado(int x, int y, int ancho, uint8_t color, const char *s) {
    char t[COLS + 1];
    int n = 0;
    while (s[n] && n < ancho && n < COLS) { t[n] = s[n]; n++; }
    if (s[n] && n > 3) { t[n - 1] = '.'; t[n - 2] = '.'; t[n - 3] = '.'; }
    t[n] = '\0';
    kvga_texto_en(x, y, color, t);
}

static void pantalla_resultados(void) {
    int sel = 0;
    char aviso[80] = "";
    while (1) {
        if (sel >= num_res) sel = num_res > 0 ? num_res - 1 : 0;
        kvga_barra_titulo("ARGOS - NAVEGADOR WEB (TEXTO)");
        kvga_limpiar_area(1, 24, 0x07);
        kvga_texto_en(1, 1, 0x0B, "Búsqueda: ");
        texto_cortado(11, 1, 44, 0x0F, ultima_busqueda);
        char pg[40], n1[8];
        n_num((uint32_t)res_pag, n1);
        int p = 0;
        const char *a = "Pág ";
        for (int i = 0; a[i]; i++) pg[p++] = a[i];
        for (int i = 0; n1[i]; i++) pg[p++] = n1[i];
        const char *b = " | ";
        for (int i = 0; b[i]; i++) pg[p++] = b[i];
        for (int i = 0; res_fuente[i] && p < 38; i++) pg[p++] = res_fuente[i];
        pg[p] = '\0';
        kvga_texto_en(79 - p, 1, 0x08, pg);

        /* 8 resultados de 2 líneas: título y dirección */
        for (int i = 0; i < num_res; i++) {
            int y = 3 + i * 2;
            uint8_t ct = (i == sel) ? 0x30 : 0x0F;
            if (i == sel) { char f[81]; for (int c = 0; c < COLS; c++) f[c] = ' '; f[COLS] = '\0'; kvga_texto_en(0, y, 0x30, f); }
            char nn[6]; n_num((uint32_t)(i + 1), nn);
            kvga_texto_en(1, y, (i == sel) ? 0x30 : 0x0E, nn);
            texto_cortado(4, y, 75, ct, res[i].titulo);
            texto_cortado(4, y + 1, 75, 0x02, res[i].url);
        }
        /* Resumen del seleccionado */
        for (int x = 0; x < COLS; x++) kvga_put_cell(x, 19, '-', 0x08);
        if (num_res > 0) {
            const char *s = res[sel].resumen;
            int len = n_len(s), pos = 0;
            for (int fila = 0; fila < 3 && pos < len; fila++) {
                char t[80]; int n = 0;
                int cut = len - pos > 78 ? 78 : len - pos;
                if (len - pos > 78) { int k = cut; while (k > 40 && s[pos + k] != ' ') k--; if (k > 40) cut = k; }
                while (n < cut) { t[n] = s[pos + n]; n++; }
                t[n] = '\0';
                kvga_texto_en(1, 20 + fila, 0x07, t);
                pos += cut;
                while (s[pos] == ' ') pos++;
            }
        }
        if (aviso[0]) { barra_abajo(aviso, 0x1E); aviso[0] = '\0'; }
        else barra_abajo("1-8 | Enter: Leer | A: Descargar | Izq/Der: Págs | N: Nueva | D: Ir a | ESC", 0x1F);
        kset_cursor(0, 3 + sel * 2);

        int k = teclado_getkey();
        if (k == KEY_ESC || k == 'q' || k == 'Q') break;
        else if (k == KEY_UP && num_res) sel = (sel + num_res - 1) % num_res;
        else if (k == KEY_DOWN && num_res) sel = (sel + 1) % num_res;
        else if (k >= '1' && k <= '8' && (k - '1') < num_res) sel = k - '1';
        else if (k == KEY_ENTER && num_res) lector(res[sel].id, 0, 0);
        else if ((k == 'a' || k == 'A') && num_res) {          /* Mejora 9 */
            const char *err = 0;
            int r = descargas_encolar(DESC_WEB, 1, res[sel].id, res[sel].titulo, &err);
            if (r == 0) n_cpy(aviso, "Agregada a la cola de descargas (/Descargas).", 76);
            else if (r < 0) n_cpy(aviso, err ? err : "No se pudo agregar a la cola.", 76);
        }
        else if (k == KEY_RIGHT || k == KEY_PGDN) {
            if (!res_mas) n_cpy(aviso, "No hay más resultados.", 76);
            else { char q[96]; n_cpy(q, ultima_busqueda, sizeof(q)); barra_abajo("Buscando...", 0x1E); if (buscar(q, res_pag + 1) > 0) sel = 0; }
        } else if (k == KEY_LEFT || k == KEY_PGUP) {
            if (res_pag <= 1) n_cpy(aviso, "Ya estás en la primera página.", 76);
            else { char q[96]; n_cpy(q, ultima_busqueda, sizeof(q)); barra_abajo("Buscando...", 0x1E); if (buscar(q, res_pag - 1) > 0) sel = 0; }
        } else if (k == 'n' || k == 'N') {
            char q[96] = "";
            if (pedir_texto("Nueva búsqueda en Internet", "Buscar: ", q, 90)) {
                barra_abajo("Buscando...", 0x1E);
                int r = buscar(q, 1);
                if (r > 0) sel = 0;
                else if (r != -5) n_cpy(aviso, r == 0 ? "Sin resultados. Prueba con otras palabras." : "No responde la pasarela.", 76);
            }
        } else if (k == 'd' || k == 'D') {
            char dir[200] = "";
            if (pedir_texto("Ir a una dirección (ej: es.wikipedia.org/wiki/Linux)", "Dirección: ", dir, 190))
                lector(0, dir, 0);
        }
    }
}

/* Abre el navegador: pide qué buscar y muestra los resultados */
static void abrir_con(const char *q) {
    char consulta[96];
    n_cpy(consulta, q ? q : "", sizeof(consulta));
    if (!consulta[0]) {
        kvga_barra_titulo("ARGOS - NAVEGADOR WEB (TEXTO)");
        kvga_limpiar_area(1, 24, 0x07);
        kvga_texto_en(3, 4, 0x0F, "Escribe lo que quieras buscar en Internet.");
        kvga_texto_en(3, 5, 0x08, "Verás las páginas como texto, sin imágenes. También puedes escribir");
        kvga_texto_en(3, 6, 0x08, "una dirección: empieza con 'ir ' (ej: ir es.wikipedia.org/wiki/Linux).");
        if (!pedir_texto("Buscar en Internet", "Buscar: ", consulta, 90)) { kclear(); return; }
    }
    if (n_empieza(consulta, "ir ") && consulta[3]) { lector(0, consulta + 3, 0); kclear(); return; }
    kvga_barra_titulo("ARGOS - NAVEGADOR WEB (TEXTO)");
    kvga_limpiar_area(1, 24, 0x07);
    kvga_texto_en(3, 10, 0x0E, "Buscando en Internet...");
    int r = buscar(consulta, 1);
    if (r <= 0) {
        if (r == -5) { kclear(); return; }
        barra_abajo(r == 0 ? "Sin resultados. Prueba con otras palabras. Pulsa una tecla."
                           : "No responde la pasarela. Revisa Internet -> 6. Pulsa una tecla.", 0x1E);
        teclado_getkey();
        kclear();
        return;
    }
    pantalla_resultados();
    kclear();
}

void navegador_abrir_desde_menu(void) { abrir_con(0); }

/* Consola: "web <búsqueda>" o "web ir <dirección>" */
void navegador_cmd(const char *args) {
    while (*args == ' ') args++;
    if (!*args) {
        kprint("Uso: web <lo que quieres buscar>\n");
        kprint("     web ir <dirección>      (ej: web ir es.wikipedia.org/wiki/Linux)\n");
        return;
    }
    abrir_con(args);
}
