#include <stdint.h>
#include "fs.h"
#include "mem.h"
#include "teclado.h"
#include "tuberia.h"
#include "recordatorio.h"
#include "reloj.h"
#include "proc.h"
#include "multitarea.h"
#include "audit.h"
#include "net.h"
#include "scholar.h"
#include "ui.h"
#include "apps.h"
#include "juegos.h"
#include "monitor.h"
#include "youtube.h"
#include "navegador.h"
#include "servidor_web.h"
#include "basedatos.h"
#include "descargas.h"
#include "tutorial.h"

#define VGA_ADDR 0xB8000
#define COLS 80
#define ROWS 25
#define COLOR_BARRA   0x1F  /* blanco sobre azul */
#define COLOR_RELOJ   0x1E  /* amarillo sobre azul */
#define COLOR_MORADO  0x05
#define COLOR_CELESTE 0x0B

static volatile uint16_t * const vga = (volatile uint16_t *)VGA_ADDR;
static int cx = 0;
static int cy = 2;
static uint8_t color_actual = 0x07;

/* ==================== TEMAS VISUALES (0=Argos, 1=Claro, 2=Retro) ==================== */
static int tema_actual = 0;

int kernel_get_tema(void) { return tema_actual; }

void kernel_set_tema(int t) {
    if (t >= 0 && t <= 2) tema_actual = t;
}

const char *kernel_tema_nombre(void) {
    if (tema_actual == 1) return "Lectura Claro";
    if (tema_actual == 2) return "Retro Verde";
    return "Argos Azul";
}

uint8_t kcol_fondo(void)    { return tema_actual == 1 ? 0x70 : (tema_actual == 2 ? 0x0A : 0x07); }
uint8_t kcol_barra(void)    { return tema_actual == 2 ? 0x20 : 0x1F; }
uint8_t kcol_reloj(void)    { return tema_actual == 2 ? 0x2F : 0x1E; }
uint8_t kcol_caja(void)     { return tema_actual == 1 ? 0x70 : (tema_actual == 2 ? 0x0A : 0x1F); }
uint8_t kcol_borde(void)    { return tema_actual == 1 ? 0x71 : (tema_actual == 2 ? 0x02 : 0x1B); }
uint8_t kcol_caja_tit(void) { return tema_actual == 1 ? 0x71 : (tema_actual == 2 ? 0x0F : 0x1E); }
uint8_t kcol_caja_ten(void) { return tema_actual == 1 ? 0x78 : (tema_actual == 2 ? 0x02 : 0x17); }
uint8_t kcol_sel(void)      { return tema_actual == 1 ? 0x1F : (tema_actual == 2 ? 0x20 : 0x30); }
uint8_t kcol_acento(void)   { return tema_actual == 1 ? 0x71 : (tema_actual == 2 ? 0x0A : 0x0B); }
uint8_t kcol_titulo(void)   { return tema_actual == 1 ? 0x75 : (tema_actual == 2 ? 0x0F : 0x0D); }
uint8_t kcol_ok(void)       { return tema_actual == 1 ? 0x72 : 0x0A; }
uint8_t kcol_aviso(void)    { return tema_actual == 1 ? 0x74 : 0x0E; }
uint8_t kcol_tenue(void)    { return tema_actual == 1 ? 0x78 : (tema_actual == 2 ? 0x02 : 0x08); }
uint8_t kcol_dato(void)     { return tema_actual == 1 ? 0x70 : 0x0F; }

void kernel_guardar_prefs(void) {
    fs_guardar_prefs((uint8_t)teclado_get_layout(), (int8_t)reloj_get_tz(), (uint8_t)tema_actual);
}

#define MAX_USUARIOS 8

typedef struct {
    char nombre_corto[16];
    char nombre_completo[24];
    char desc_permisos[24];
    char clave[24];
    int  rol;
} usuario_t;

static usuario_t usuarios[MAX_USUARIOS];
static int num_usuarios = 0;
static int usuario_activo = 0;
static char usr_io_buf[1024];
static volatile int modo_suspendido = 0;
static volatile int modo_video_dac = 0;

static void k_scpy(char *d, const char *s, int max) {
    int i = 0;
    while (i < max - 1 && s && s[i]) { d[i] = s[i]; i++; }
    d[i] = '\0';
}

static const char *rol_desc_str(int rol) {
    if (rol == ROL_ADMIN) return "Todos los permisos";
    if (rol == ROL_INVITADO) return "Solo lectura";
    return "Lectura y escritura";
}

static void usuarios_agregar_mem(const char *corto, const char *completo, const char *clave, int rol) {
    if (num_usuarios >= MAX_USUARIOS) return;
    usuario_t *u = &usuarios[num_usuarios++];
    k_scpy(u->nombre_corto, corto, sizeof(u->nombre_corto));
    k_scpy(u->nombre_completo, completo, sizeof(u->nombre_completo));
    k_scpy(u->desc_permisos, rol_desc_str(rol), sizeof(u->desc_permisos));
    k_scpy(u->clave, clave ? clave : "", sizeof(u->clave));
    u->rol = rol;
}

static int usuario_existe_corto(const char *corto) {
    for (int i = 0; i < num_usuarios; i++) {
        const char *a = usuarios[i].nombre_corto;
        const char *b = corto;
        while (*a && *a == *b) { a++; b++; }
        if (*a == *b) return 1;
    }
    return 0;
}

static void usuarios_cargar(void) {
    num_usuarios = 0;
    usuarios_agregar_mem("admin",    "Administrador Argos", "argos", ROL_ADMIN);
    usuarios_agregar_mem("usuario",  "Usuario Común",       "1234",  ROL_USUARIO);
    usuarios_agregar_mem("invitado", "Invitado",            "",      ROL_INVITADO);

    int n = fs_leer_raiz_archivo("usuarios.txt", usr_io_buf, sizeof(usr_io_buf));
    if (n <= 0) return;

    int i = 0;
    while (i < n && num_usuarios < MAX_USUARIOS) {
        int j = i;
        while (j < n && usr_io_buf[j] != '\n') j++;
        int llen = j - i;
        if (llen > 0 && usr_io_buf[i + llen - 1] == '\r') llen--;
        const char *ln = usr_io_buf + i;
        i = j + 1;
        if (llen < 5) continue;

        /* Formato: corto|completo|rol|clave */
        char corto[16], completo[24], clave[24];
        int p = 0, c1 = 0, c2 = 0, c3 = 0;
        while (p < llen && ln[p] != '|' && c1 < 15) corto[c1++] = ln[p++];
        corto[c1] = '\0';
        if (p >= llen || ln[p] != '|') continue;
        p++;

        while (p < llen && ln[p] != '|' && c2 < 23) completo[c2++] = ln[p++];
        completo[c2] = '\0';
        if (p >= llen || ln[p] != '|') continue;
        p++;

        if (p >= llen) continue;
        int rol = ROL_USUARIO;
        if (ln[p] == '0') rol = ROL_ADMIN;
        else if (ln[p] == '2') rol = ROL_INVITADO;
        while (p < llen && ln[p] != '|') p++;
        if (p < llen && ln[p] == '|') p++;

        while (p < llen && c3 < 23) clave[c3++] = ln[p++];
        clave[c3] = '\0';

        if (corto[0] && !usuario_existe_corto(corto)) {
            usuarios_agregar_mem(corto, completo[0] ? completo : corto, clave, rol);
        }
    }
}

static int usuarios_guardar(void) {
    int p = 0;
    for (int i = 3; i < num_usuarios && p < (int)sizeof(usr_io_buf) - 80; i++) {
        usuario_t *u = &usuarios[i];
        for (int k = 0; u->nombre_corto[k]; k++) usr_io_buf[p++] = u->nombre_corto[k];
        usr_io_buf[p++] = '|';
        for (int k = 0; u->nombre_completo[k]; k++) usr_io_buf[p++] = u->nombre_completo[k];
        usr_io_buf[p++] = '|';
        usr_io_buf[p++] = (u->rol == ROL_ADMIN) ? '0' : (u->rol == ROL_INVITADO ? '2' : '1');
        usr_io_buf[p++] = '|';
        for (int k = 0; u->clave[k]; k++) usr_io_buf[p++] = u->clave[k];
        usr_io_buf[p++] = '\n';
    }
    usr_io_buf[p] = '\0';

    int rol_prev = fs_get_rol();
    fs_set_rol(ROL_ADMIN);
    const char *err = 0;
    int r = fs_guardar_raiz_archivo("usuarios.txt", usr_io_buf, &err);
    if (r == 0 && fs_estado_disco() != -2) {
        fs_save_silencioso(&err);
    }
    fs_set_rol(rol_prev);
    return r;
}

const char *kernel_usuario_corto(void) {
    return usuarios[usuario_activo].nombre_corto;
}

const char *kernel_usuario_nombre_completo(void) {
    return usuarios[usuario_activo].nombre_completo;
}

const char *kernel_usuario_desc_permisos(void) {
    return usuarios[usuario_activo].desc_permisos;
}

static inline void outb(uint16_t port, uint8_t val) {
    __asm__ volatile("outb %0, %1" : : "a"(val), "Nd"(port));
}
static inline uint8_t inb(uint16_t port) {
    uint8_t r;
    __asm__ volatile("inb %1, %0" : "=a"(r) : "Nd"(port));
    return r;
}

static void cursor_init(void) {
    outb(0x3D4, 0x0A); outb(0x3D5, (uint8_t)((inb(0x3D5) & 0xC0) | 13));
    outb(0x3D4, 0x0B); outb(0x3D5, (uint8_t)((inb(0x3D5) & 0xE0) | 15));
}
static void cursor_ocultar(void) {
    outb(0x3D4, 0x0A); outb(0x3D5, 0x20);
}
static void cursor_mover(void) {
    uint16_t pos = (uint16_t)(cy * COLS + cx);
    outb(0x3D4, 0x0F); outb(0x3D5, (uint8_t)(pos & 0xFF));
    outb(0x3D4, 0x0E); outb(0x3D5, (uint8_t)(pos >> 8));
}
static void cursor_pos(int x, int y) {
    cx = x;
    cy = y;
    cursor_mover();
}

static void vga_fuente_tildes(void) {
    static const uint8_t base[4] = { 'A', 'I', 'O', 'U' };
    static const uint8_t destino[4] = { 0x9B, 0x9C, 0x9D, 0x9E };
    volatile uint8_t *fuente = (volatile uint8_t *)0xA0000;

    outb(0x3C4, 0x02); outb(0x3C5, 0x04);
    outb(0x3C4, 0x04); outb(0x3C5, 0x07);
    outb(0x3CE, 0x04); outb(0x3CF, 0x02);
    outb(0x3CE, 0x05); outb(0x3CF, 0x00);
    outb(0x3CE, 0x06); outb(0x3CF, 0x04);

    for (int k = 0; k < 4; k++) {
        uint8_t g[16];
        for (int r = 0; r < 16; r++) g[r] = fuente[base[k] * 32 + r];
        volatile uint8_t *d = fuente + destino[k] * 32;
        d[0] = 0x0C;
        d[1] = 0x18;
        d[2] = 0x00;
        for (int r = 3; r < 16; r++) d[r] = g[r - 1];
    }

    outb(0x3C4, 0x02); outb(0x3C5, 0x03);
    outb(0x3C4, 0x04); outb(0x3C5, 0x03);
    outb(0x3CE, 0x04); outb(0x3CF, 0x00);
    outb(0x3CE, 0x05); outb(0x3CF, 0x10);
    outb(0x3CE, 0x06); outb(0x3CF, 0x0E);
}

void kset_color(uint8_t c) {
    color_actual = c;
}

static uint8_t utf8_a_vga(uint8_t a, uint8_t b) {
    if (a == 0xC3) {
        switch (b) {
            case 0x81: return 0x9B;
            case 0x89: return 0x90;
            case 0x8D: return 0x9C;
            case 0x93: return 0x9D;
            case 0x9A: return 0x9E;
            case 0x91: return 0xA5;
            case 0x9C: return 0x9A;
            case 0xA1: return 0xA0;
            case 0xA9: return 0x82;
            case 0xAD: return 0xA1;
            case 0xB3: return 0xA2;
            case 0xBA: return 0xA3;
            case 0xB1: return 0xA4;
            case 0xBC: return 0x81;
        }
    } else if (a == 0xC2) {
        switch (b) {
            case 0xBF: return 0xA8;
            case 0xA1: return 0xAD;
            case 0xBA: return 0xA7;
            case 0xB0: return 0xF8;
        }
    }
    return '?';
}

void kget_cursor(int *x, int *y) {
    if (x) *x = cx;
    if (y) *y = cy;
}

static int largo_visible(const char *s) {
    int n = 0;
    const uint8_t *p = (const uint8_t *)s;
    while (*p) {
        if ((*p == 0xC3 || *p == 0xC2) && (p[1] & 0xC0) == 0x80) p += 2;
        else p++;
        n++;
    }
    return n;
}

static void vga_texto_en(int x, int y, uint8_t color, const char *s) {
    const uint8_t *p = (const uint8_t *)s;
    while (*p && x < COLS) {
        uint8_t c = *p++;
        uint8_t glifo;
        if ((c == 0xC3 || c == 0xC2) && (*p & 0xC0) == 0x80) {
            glifo = utf8_a_vga(c, *p++);
        } else {
            glifo = c;
        }
        vga[y * COLS + x] = (uint16_t)((color << 8) | glifo);
        x++;
    }
}

static void vga_dibujar_caja(int x0, int y0, int ancho, int alto, uint8_t color_fondo, uint8_t color_borde) {
    for (int y = y0; y < y0 + alto; y++) {
        for (int x = x0; x < x0 + ancho; x++) {
            uint8_t ch = ' ';
            uint8_t col = color_fondo;
            if (y == y0 || y == y0 + alto - 1) {
                ch = (x == x0 || x == x0 + ancho - 1) ? '+' : '-';
                col = color_borde;
            } else if (x == x0 || x == x0 + ancho - 1) {
                ch = '|';
                col = color_borde;
            }
            vga[y * COLS + x] = (uint16_t)((col << 8) | ch);
        }
    }
}

/* Mejora 4: 1 si se puede dibujar en la pantalla de texto (no suspendida). */
int kernel_pantalla_texto_ok(void) {
    return !modo_suspendido && !modo_video_dac;
}

void kdibujar_reloj_barra(uint8_t h, uint8_t m, uint8_t s) {
    if (modo_suspendido) return;
    char buf[9];
    buf[0] = (char)('0' + (h / 10));
    buf[1] = (char)('0' + (h % 10));
    buf[2] = ':';
    buf[3] = (char)('0' + (m / 10));
    buf[4] = (char)('0' + (m % 10));
    buf[5] = ':';
    buf[6] = (char)('0' + (s / 10));
    buf[7] = (char)('0' + (s % 10));
    buf[8] = '\0';
    for (int i = 0; i < 8; i++) {
        vga[71 + i] = (uint16_t)(((modo_video_dac ? 0x0F : kcol_reloj()) << 8) | (uint8_t)buf[i]);
    }
}

static void barra_titulo(const char *t) {
    int largo = largo_visible(t);
    int ini = (COLS - largo) / 2;
    uint8_t cb = kcol_barra();
    for (int i = 0; i < COLS; i++) vga[i] = (uint16_t)((cb << 8) | ' ');
    vga_texto_en(ini, 0, cb, t);
    reloj_refrescar_barra();
}


void kvga_texto_en(int x, int y, uint8_t color, const char *s) {
    vga_texto_en(x, y, color, s);
}

void kvga_dibujar_caja(int x0, int y0, int ancho, int alto, uint8_t fondo, uint8_t borde) {
    vga_dibujar_caja(x0, y0, ancho, alto, fondo, borde);
}

void kvga_barra_titulo(const char *t) {
    barra_titulo(t);
}

/* Modo Fácil con íconos: escribe UN carácter de la tabla VGA (CP437) tal
 * cual, sin pasar por la conversión UTF-8. Así se pueden usar los bloques
 * █ ▀ ▄ ▌ ▐ (0xDB, 0xDF, 0xDC, 0xDD, 0xDE) para dibujar los íconos. */
void kvga_poner(int x, int y, uint8_t color, uint8_t glifo) {
    if (x < 0 || x >= COLS || y < 0 || y >= ROWS) return;
    vga[y * COLS + x] = (uint16_t)((color << 8) | glifo);
}

void kvga_limpiar_area(int y_ini, int y_fin, uint8_t color) {
    if (y_ini < 0) y_ini = 0;
    if (y_fin >= ROWS) y_fin = ROWS - 1;
    for (int y = y_ini; y <= y_fin; y++) {
        for (int x = 0; x < COLS; x++) {
            vga[y * COLS + x] = (uint16_t)((color << 8) | ' ');
        }
    }
}

/* ==================== HARDWARE VGA DAC Y 16 COLORES DE FONDO ==================== */
static uint8_t vga_ac_map[16] = { 0, 1, 2, 3, 4, 5, 20, 7, 56, 57, 58, 59, 60, 61, 62, 63 };
static uint8_t vga_pal_orig[16][3];
static uint8_t vga_ac10_orig = 0x0C;
static int     vga_pal_guardada = 0;

void kvga_cursor_visible(int vis) {
    if (vis) cursor_init();
    else cursor_ocultar();
}

void kvga_set_blink(int enabled) {
    (void)inb(0x3DA);
    outb(0x3C0, 0x10);
    uint8_t val = inb(0x3C1);
    if (enabled) val |= 0x08;
    else val &= (uint8_t)~0x08;
    (void)inb(0x3DA);
    outb(0x3C0, 0x10);
    outb(0x3C0, val);
    (void)inb(0x3DA);
    outb(0x3C0, 0x20); /* PAS=1: reactivar salida de video */
}

void kvga_paleta_guardar(void) {
    if (vga_pal_guardada) return;
    /* Guardar registro 0x10 del Attribute Controller */
    (void)inb(0x3DA);
    outb(0x3C0, 0x10);
    vga_ac10_orig = inb(0x3C1);

    /* Leer mapa interno EGA->DAC (0..15) */
    for (int i = 0; i < 16; i++) {
        (void)inb(0x3DA);
        outb(0x3C0, (uint8_t)i);
        uint8_t idx = inb(0x3C1) & 0x3F;
        if (idx < 64) vga_ac_map[i] = idx;
    }
    (void)inb(0x3DA);
    outb(0x3C0, 0x20);

    /* Leer RGB (6 bits por canal) actual del DAC para cada uno de los 16 colores */
    for (int i = 0; i < 16; i++) {
        outb(0x3C7, vga_ac_map[i]);
        vga_pal_orig[i][0] = inb(0x3C9) & 0x3F;
        vga_pal_orig[i][1] = inb(0x3C9) & 0x3F;
        vga_pal_orig[i][2] = inb(0x3C9) & 0x3F;
    }
    vga_pal_guardada = 1;
}

void kvga_paleta_aplicar(const uint8_t rgb6[16][3]) {
    kvga_paleta_guardar();
    kvga_set_blink(0); /* Desactivar parpadeo: habilita 16 colores de fondo */
    modo_video_dac = 1;
    for (int i = 0; i < 16; i++) {
        outb(0x3C8, vga_ac_map[i]);
        outb(0x3C9, rgb6[i][0] & 0x3F);
        outb(0x3C9, rgb6[i][1] & 0x3F);
        outb(0x3C9, rgb6[i][2] & 0x3F);
    }
}

void kvga_paleta_restaurar(int restaurar_blink) {
    if (!vga_pal_guardada) return;
    for (int i = 0; i < 16; i++) {
        outb(0x3C8, vga_ac_map[i]);
        outb(0x3C9, vga_pal_orig[i][0] & 0x3F);
        outb(0x3C9, vga_pal_orig[i][1] & 0x3F);
        outb(0x3C9, vga_pal_orig[i][2] & 0x3F);
    }
    modo_video_dac = 0;
    if (restaurar_blink) {
        (void)inb(0x3DA);
        outb(0x3C0, 0x10);
        outb(0x3C0, vga_ac10_orig);
        (void)inb(0x3DA);
        outb(0x3C0, 0x20);
    } else {
        kvga_set_blink(0);
    }
}

void kvga_put_cell(int x, int y, uint8_t ch, uint8_t color) {
    if (x >= 0 && x < COLS && y >= 0 && y < ROWS) {
        vga[y * COLS + x] = (uint16_t)((color << 8) | ch);
    }
}

void kset_cursor(int x, int y) {
    cursor_pos(x, y);
}

void kclear(void) {
    for (int i = 0; i < COLS * ROWS; i++) vga[i] = (0x07 << 8) | ' ';
    barra_titulo("ARGOS - SISTEMA OPERATIVO");
    cx = 0;
    cy = 2;
    color_actual = 0x07;
    cursor_mover();
}

static void uint_a_str(uint32_t v, char *out) {
    char tmp[12];
    int n = 0;
    do { tmp[n++] = (char)('0' + (v % 10)); v /= 10; } while (v);
    for (int i = 0; i < n; i++) out[i] = tmp[n - 1 - i];
    out[n] = '\0';
}

static void kscroll(void);

/* Renderiza la linea de entrada del shell con cursor libre y seleccion visual */
void krender_linea_input(int *start_x, int *start_y, const char *buf,
                         int len, int cur, int sel_a, int sel_b, int *prev_len) {
    int max_i = (len > *prev_len) ? len : *prev_len;
    int max_pos = (*start_x) + max_i;
    int rows_needed = (max_pos / COLS) + 1;
    while ((*start_y) + rows_needed > ROWS && (*start_y) > 2) {
        kscroll();
        (*start_y)--;
    }

    int base = (*start_y) * COLS + (*start_x);
    for (int i = 0; i < len; i++) {
        int pos = base + i;
        if (pos >= 2 * COLS && pos < ROWS * COLS) {
            uint8_t col = (sel_a < sel_b && i >= sel_a && i < sel_b) ? 0x30 : 0x07;
            vga[pos] = (uint16_t)((col << 8) | (uint8_t)buf[i]);
        }
    }
    for (int i = len; i < *prev_len; i++) {
        int pos = base + i;
        if (pos >= 2 * COLS && pos < ROWS * COLS) {
            vga[pos] = (0x07 << 8) | ' ';
        }
    }

    int cpos = base + cur;
    if (cpos >= ROWS * COLS) cpos = ROWS * COLS - 1;
    cx = cpos % COLS;
    cy = cpos / COLS;
    cursor_mover();
    *prev_len = len;
}

/* Renderiza el editor de archivos completo (barra superior, 22 filas con scroll y seleccion, barra inferior) */
void krender_editor_doc(const char *nombre, const char *buf, int len, int cur,
                        int sel_a, int sel_b, int max_bytes, int modificado,
                        int *scroll_row, const char *estado_msg) {
    /* 1) Calcular fila y columna de documento donde esta el cursor */
    int cur_r = 0, cur_c = 0;
    for (int i = 0; i < cur && i < len; i++) {
        if (buf[i] == '\n') { cur_r++; cur_c = 0; }
        else {
            cur_c++;
            if (cur_c >= COLS) { cur_r++; cur_c = 0; }
        }
    }
    if (cur_r < *scroll_row) *scroll_row = cur_r;
    if (cur_r >= *scroll_row + 22) *scroll_row = cur_r - 21;

    /* 2) Barra superior (fila 0): EDITOR | archivo* | bytes/1023 B | Lx:Cy + reloj */
    for (int i = 0; i < 70; i++) vga[i] = (COLOR_BARRA << 8) | ' ';
    int x = 1;
    const char *pre = "EDITOR | ";
    for (int i = 0; pre[i] && x < 70; i++) vga[x++] = (uint16_t)((COLOR_BARRA << 8) | (uint8_t)pre[i]);
    for (int i = 0; nombre[i] && i < 18 && x < 70; i++)
        vga[x++] = (uint16_t)((0x1B << 8) | (uint8_t)nombre[i]);
    if (modificado && x < 70) vga[x++] = (uint16_t)((0x1E << 8) | '*');

    const char *sep = " | ";
    for (int i = 0; sep[i] && x < 70; i++) vga[x++] = (uint16_t)((COLOR_BARRA << 8) | (uint8_t)sep[i]);

    char b1[12], b2[12], bl[12], bc[12];
    uint_a_str((uint32_t)len, b1);
    uint_a_str((uint32_t)max_bytes, b2);
    uint_a_str((uint32_t)(cur_r + 1), bl);
    uint_a_str((uint32_t)(cur_c + 1), bc);

    uint8_t col_cnt = (len >= max_bytes - 64) ? 0x1E : 0x1A;
    if (len >= max_bytes) col_cnt = 0x1C;
    for (int i = 0; b1[i] && x < 70; i++) vga[x++] = (uint16_t)((col_cnt << 8) | (uint8_t)b1[i]);
    if (x < 70) vga[x++] = (uint16_t)((COLOR_BARRA << 8) | '/');
    for (int i = 0; b2[i] && x < 70; i++) vga[x++] = (uint16_t)((COLOR_BARRA << 8) | (uint8_t)b2[i]);
    const char *sb_txt = " B | L";
    for (int i = 0; sb_txt[i] && x < 70; i++) vga[x++] = (uint16_t)((COLOR_BARRA << 8) | (uint8_t)sb_txt[i]);
    for (int i = 0; bl[i] && x < 70; i++) vga[x++] = (uint16_t)((0x1F << 8) | (uint8_t)bl[i]);
    if (x < 70) vga[x++] = (uint16_t)((COLOR_BARRA << 8) | ':');
    if (x < 70) vga[x++] = (uint16_t)((COLOR_BARRA << 8) | 'C');
    for (int i = 0; bc[i] && x < 70; i++) vga[x++] = (uint16_t)((0x1F << 8) | (uint8_t)bc[i]);
    reloj_refrescar_barra();

    /* 3) Limpiar filas 1..23 y renderizar texto con seleccion */
    for (int i = COLS; i < 24 * COLS; i++) vga[i] = (0x07 << 8) | ' ';

    int r = 0, c = 0;
    for (int i = 0; i < len; i++) {
        uint8_t col = (sel_a < sel_b && i >= sel_a && i < sel_b) ? 0x30 : 0x07;
        if (buf[i] == '\n') {
            if (r >= *scroll_row && r < *scroll_row + 22 && col == 0x30) {
                int sy = 2 + (r - *scroll_row);
                vga[sy * COLS + c] = (uint16_t)((0x30 << 8) | ' ');
            }
            r++; c = 0;
        } else {
            if (r >= *scroll_row && r < *scroll_row + 22) {
                int sy = 2 + (r - *scroll_row);
                vga[sy * COLS + c] = (uint16_t)((col << 8) | (uint8_t)buf[i]);
            }
            c++;
            if (c >= COLS) { r++; c = 0; }
        }
    }

    /* 4) Barra inferior de atajos / aviso (fila 24) */
    for (int i = 0; i < COLS; i++) vga[24 * COLS + i] = (COLOR_BARRA << 8) | ' ';
    if (estado_msg && estado_msg[0]) {
        vga_texto_en(1, 24, 0x1E, estado_msg);
        vga_texto_en(53, 24, 0x17, "| ESC: Salir");
    } else {
        vga_texto_en(1, 24, 0x1F, "^Z Deshacer | ^Y Rehacer | ^F Buscar | ^R Reemplazar | ^C ^X ^V | ESC Salir");
    }

    /* 5) Ubicar cursor fisico */
    cx = cur_c;
    cy = 2 + (cur_r - *scroll_row);
    cursor_mover();
}

static void kscroll(void) {
    for (int r = 2; r < ROWS - 1; r++) {
        for (int c = 0; c < COLS; c++) {
            vga[r * COLS + c] = vga[(r + 1) * COLS + c];
        }
    }
    for (int c = 0; c < COLS; c++) {
        vga[(ROWS - 1) * COLS + c] = (0x07 << 8) | ' ';
    }
    cy = ROWS - 1;
}

void kputc(char c) {
    /* Mejora 5: si hay una tubería activa, la salida va al buffer, no a la pantalla */
    if (tuberia_capturando()) { tuberia_putc(c); return; }
    if (c == '\n') { cx = 0; cy++; }
    else if (c == '\b') {
        if (cx > 0) cx--;
        else if (cy > 2) { cy--; cx = COLS - 1; }
        vga[cy * COLS + cx] = (0x07 << 8) | ' ';
    } else {
        vga[cy * COLS + cx] = (uint16_t)((color_actual << 8) | (uint8_t)c);
        cx++;
        if (cx >= COLS) { cx = 0; cy++; }
    }
    if (cy >= ROWS) kscroll();
    cursor_mover();
}

void kprint(const char *s) {
    const uint8_t *p = (const uint8_t *)s;
    while (*p) {
        uint8_t c = *p++;
        if ((c == 0xC3 || c == 0xC2) && (*p & 0xC0) == 0x80) {
            kputc((char)utf8_a_vga(c, *p++));
        } else {
            kputc((char)c);
        }
    }
}

void kprint_pad(const char *s, int ancho) {
    int visibles = largo_visible(s);
    kprint(s);
    while (visibles++ < ancho) kputc(' ');
}

void kprint_hex(uint32_t v, int digitos) {
    static const char hex[] = "0123456789ABCDEF";
    kputc('0'); kputc('x');
    for (int i = digitos - 1; i >= 0; i--) kputc(hex[(v >> (i * 4)) & 0xF]);
}

void kprint_dec(uint32_t v) {
    char buf[11];
    int n = 0;
    do { buf[n++] = (char)('0' + v % 10); v /= 10; } while (v);
    while (n--) kputc(buf[n]);
}

void kprint_logo(void) {
    kset_color(COLOR_MORADO);
    kprint("           ..\n");
    kprint("          :##:\n");
    kprint("         :####:           T E C N O L Ó G I C O\n");
    kprint("        :######:          U N I V E R S I T A R I O\n");
    kprint("       :###::###:\n");
    kset_color(COLOR_CELESTE);
    kprint("      :###:++:###:         ###   ####   ####   ###   ####\n");
    kprint("     :###:++++:###:       #   #  #   # #      #   # #\n");
    kprint("    :###:++##++:###:      #####  ####  #  ##  #   #  ###\n");
    kprint("   :###:++####++:###:     #   #  #  #  #   #  #   #     #\n");
    kprint("  :###:++++++++++:###:    #   #  #   #  ####   ###  ####\n");
    kprint(" :###:============:###:\n\n");
    kset_color(0x07);
}

int kconfirmar_guardar(const char *nombre) {
    int opcion = 1;
    const int x0 = 13, y0 = 8, ancho = 54, alto = 9;

    while (1) {
        vga_dibujar_caja(x0, y0, ancho, alto, 0x1F, 0x1B);
        vga_texto_en(x0 + 6, y0 + 2, 0x1F, "¿Desea guardar la edición de este archivo?");

        vga_texto_en(x0 + 6, y0 + 3, 0x1B, "Archivo: ");
        vga_texto_en(x0 + 15, y0 + 3, 0x1E, nombre);

        uint8_t col_si = (opcion == 1) ? 0x30 : 0x17;
        uint8_t col_no = (opcion == 0) ? 0x30 : 0x17;
        vga_texto_en(x0 + 13, y0 + 5, col_si, "  [  Sí  ]  ");
        vga_texto_en(x0 + 29, y0 + 5, col_no, "  [  No  ]  ");

        vga_texto_en(x0 + 3, y0 + 7, 0x17, "Flechas: elegir | Enter: aceptar | ESC: volver");
        cursor_pos(opcion == 1 ? x0 + 18 : x0 + 34, y0 + 5);

        int k = teclado_getkey();
        if (k == KEY_LEFT || k == KEY_RIGHT || k == KEY_UP || k == KEY_DOWN || k == KEY_TAB) {
            opcion = !opcion;
        } else if (k == KEY_ENTER) {
            return opcion;
        } else if (k == KEY_ESC) {
            return -1;
        }
    }
}

/* Cuadro de aviso de cambios sin guardar antes de reboot / shutdown
 * Devuelve: 0 = Guardar y continuar, 1 = Continuar sin guardar, 2 = Cancelar
 */
static int kconfirmar_energia(int es_reboot) {
    int opcion = 0;
    const int x0 = 8, y0 = 8, ancho = 64, alto = 9;

    while (1) {
        vga_dibujar_caja(x0, y0, ancho, alto, 0x1F, 0x1E);
        vga_texto_en(x0 + 5, y0 + 2, 0x1E,
            es_reboot ? "ATENCIÓN: Hay cambios sin guardar antes de reiniciar"
                      : "ATENCIÓN: Hay cambios sin guardar antes de suspender");
        vga_texto_en(x0 + 5, y0 + 3, 0x1F, "¿Desea guardar TIC340FS en el disco ATA primero?");

        uint8_t c0 = (opcion == 0) ? 0x30 : 0x17;
        uint8_t c1 = (opcion == 1) ? 0x30 : 0x17;
        uint8_t c2 = (opcion == 2) ? 0x30 : 0x17;
        vga_texto_en(x0 + 4,  y0 + 5, c0, " [ Guardar y seguir ] ");
        vga_texto_en(x0 + 28, y0 + 5, c1, " [ Sin guardar ] ");
        vga_texto_en(x0 + 47, y0 + 5, c2, " [ Cancelar ] ");

        vga_texto_en(x0 + 7, y0 + 7, 0x17, "Flechas Izq/Der: elegir | Enter: aceptar | ESC: cancelar");
        cursor_pos(opcion == 0 ? x0 + 7 : (opcion == 1 ? x0 + 31 : x0 + 50), y0 + 5);

        int k = teclado_getkey();
        if (k == KEY_LEFT) opcion = (opcion + 2) % 3;
        else if (k == KEY_RIGHT || k == KEY_TAB) opcion = (opcion + 1) % 3;
        else if (k == KEY_ENTER) return opcion;
        else if (k == KEY_ESC) return 2;
    }
}

/* ==================== PANEL SYSINFO (ESTILO NEOFETCH) ==================== */
static void cmd_sysinfo(void) {
    kclear();

    /* Logo compacto a la izquierda (filas 3..13) */
    vga_texto_en(11, 3,  COLOR_MORADO,  "..");
    vga_texto_en(10, 4,  COLOR_MORADO,  ":##:");
    vga_texto_en(9,  5,  COLOR_MORADO,  ":####:");
    vga_texto_en(8,  6,  COLOR_MORADO,  ":######:");
    vga_texto_en(7,  7,  COLOR_MORADO,  ":###::###:");
    vga_texto_en(6,  8,  COLOR_CELESTE, ":###:++:###:");
    vga_texto_en(5,  9,  COLOR_CELESTE, ":###:++++:###:");
    vga_texto_en(4,  10, COLOR_CELESTE, ":###:++##++:###:");
    vga_texto_en(3,  11, COLOR_CELESTE, ":###:++####++:###:");
    vga_texto_en(2,  12, COLOR_CELESTE, ":###:++++++++++:###:");
    vga_texto_en(1,  13, COLOR_CELESTE, ":###:============:###:");
    vga_texto_en(4,  15, 0x0F,          "TECNOLÓGICO ARGOS");
    vga_texto_en(6,  16, 0x08,          "TIC340 - x86");

    int usados = 0, archs = 0, dirs = 0;
    uint32_t bytes_fs = 0;
    fs_contar_nodos(&usados, &archs, &dirs, &bytes_fs);

    uint32_t up = reloj_uptime_seg();
    uint32_t uh = up / 3600, um = (up % 3600) / 60, us = up % 60;

    /* Columna derecha de informacion en vivo (col 27) */
    const int X = 27;

    cursor_pos(X, 3);
    kset_color(0x0A); kprint(usuarios[usuario_activo].nombre_corto);
    kset_color(0x07); kprint("@");
    kset_color(COLOR_CELESTE); kprint("argos");
    kset_color(0x08); kprint("  (ARGOS OS v8.10)");

    cursor_pos(X, 4);
    kset_color(COLOR_MORADO);
    kprint("------------------------------------------------");

    cursor_pos(X, 5);
    kset_color(COLOR_CELESTE); kprint("Usuario    : ");
    kset_color(0x0F); kprint(usuarios[usuario_activo].nombre_completo);
    kset_color(0x08); kprint(" ("); kprint(usuarios[usuario_activo].desc_permisos); kprint(")");

    cursor_pos(X, 6);
    kset_color(COLOR_CELESTE); kprint("CPU / Modo : ");
    kset_color(0x07); kprint("x86 32-bit Protegido (GDT 6 + IDT 48)");

    cursor_pos(X, 7);
    kset_color(COLOR_CELESTE); kprint("Memoria    : ");
    kset_color(0x0F); kprint_dec(mem_ram_mb()); kprint(" MB RAM");
    kset_color(0x07); kprint(" | Kernel: "); kprint_dec(mem_kernel_kb()); kprint(" KB");

    cursor_pos(X, 8);
    kset_color(COLOR_CELESTE); kprint("Paginación : ");
    if (mem_paginacion_activa()) { kset_color(0x0A); kprint("ACTIVA (CR0.PG=1)"); }
    else { kset_color(0x0C); kprint("INACTIVA"); }
    kset_color(0x07); kprint(" | #PF: ");
    kset_color(0x0E); kprint_dec(mem_pf_total());

    cursor_pos(X, 9);
    kset_color(COLOR_CELESTE); kprint("Timer PIT  : ");
    kset_color(0x07); kprint("100 Hz (IRQ0) | Tics: ");
    kset_color(0x0A); kprint_dec(reloj_ticks());

    cursor_pos(X, 10);
    kset_color(COLOR_CELESTE); kprint("Encendido  : ");
    kset_color(0x0F);
    if (uh < 10) kputc('0');
    kprint_dec(uh); kputc(':');
    if (um < 10) kputc('0');
    kprint_dec(um); kputc(':');
    if (us < 10) kputc('0');
    kprint_dec(us);
    kset_color(0x07); kprint(" | Procesos activos: ");
    kset_color(0x0F); kprint_dec(proc_activos());

    cursor_pos(X, 11);
    kset_color(COLOR_CELESTE); kprint("TIC340FS   : ");
    kset_color(0x0F); kprint_dec((uint32_t)usados); kprint("/" MAX_NODOS_TXT " nodos");
    kset_color(0x07); kprint(" ("); kprint_dec((uint32_t)archs); kprint(" arch, ");
    kprint_dec((uint32_t)dirs); kprint(" dir, "); kprint_dec(bytes_fs); kprint(" B)");

    cursor_pos(X, 12);
    kset_color(COLOR_CELESTE); kprint("Disco ATA  : ");
    if (fs_estado_disco() == -2) {
        kset_color(0x0C); kprint("No detectado (solo RAM)");
    } else if (fs_hay_cambios()) {
        kset_color(0x0E); kprint("Conectado (cambios sin guardar)");
    } else {
        kset_color(0x0A); kprint("Conectado y sincronizado");
    }

    cursor_pos(X, 13);
    kset_color(COLOR_CELESTE); kprint("Red / NIC  : ");
    if (net_tiene_ip()) {
        kset_color(0x0A); kprint("Intel e1000 | IP ");
        kset_color(0x0F); net_imprimir_ip(net_mi_ip());
    } else if (net_listo()) {
        kset_color(0x0E); kprint("Intel e1000 (sin IP, usa 'net dhcp')");
    } else {
        kset_color(0x0C); kprint("No detectada (usa Intel PRO/1000)");
    }

    cursor_pos(X, 14);
    kset_color(COLOR_CELESTE); kprint("Teclado    : ");
    kset_color(0x07); kprint(teclado_layout_nombre());
    kprint(" | Tema: "); kprint(kernel_tema_nombre());

    /* Barra de paleta de colores VGA (fila 16) */
    static const uint8_t pal[8] = { 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x0B };
    for (int i = 0; i < 8; i++) {
        int px = X + i * 4;
        uint8_t col = (i < 7) ? pal[i] : 0x3F;
        vga[16 * COLS + px]     = (uint16_t)((col << 8) | ' ');
        vga[16 * COLS + px + 1] = (uint16_t)((col << 8) | ' ');
        vga[16 * COLS + px + 2] = (uint16_t)((col << 8) | ' ');
    }

    kset_color(0x07);
    cursor_pos(0, 18);
}

void kernel_mostrar_sysinfo(void) {
    cmd_sysinfo();
}

static void pantalla_login(void);

/* ==================== SUSPENSION (APAGADO SUAVE) Y REINICIO ==================== */
static void pantalla_suspension(void) {
    modo_suspendido = 1;
    cursor_ocultar();

    /* Pantalla completamente negra (sin barra superior ni reloj) */
    for (int i = 0; i < COLS * ROWS; i++) {
        vga[i] = (0x00 << 8) | ' ';
    }

    /* Logo ASCII institucional de ARGOS centrado en pantalla negra */
    const int dx = 11;
    const int y0 = 6;
    vga_texto_en(11 + dx, y0 + 0,  COLOR_MORADO,  "..");
    vga_texto_en(10 + dx, y0 + 1,  COLOR_MORADO,  ":##:");
    vga_texto_en(9  + dx, y0 + 2,  COLOR_MORADO,  ":####:           T E C N O L Ó G I C O");
    vga_texto_en(8  + dx, y0 + 3,  COLOR_MORADO,  ":######:          U N I V E R S I T A R I O");
    vga_texto_en(7  + dx, y0 + 4,  COLOR_MORADO,  ":###::###:");
    vga_texto_en(6  + dx, y0 + 5,  COLOR_CELESTE, ":###:++:###:         ###   ####   ####   ###   ####");
    vga_texto_en(5  + dx, y0 + 6,  COLOR_CELESTE, ":###:++++:###:       #   #  #   # #      #   # #");
    vga_texto_en(4  + dx, y0 + 7,  COLOR_CELESTE, ":###:++##++:###:      #####  ####  #  ##  #   #  ###");
    vga_texto_en(3  + dx, y0 + 8,  COLOR_CELESTE, ":###:++####++:###:     #   #  #  #  #   #  #   #     #");
    vga_texto_en(2  + dx, y0 + 9,  COLOR_CELESTE, ":###:++++++++++:###:    #   #  #   #  ####   ###  ####");
    vga_texto_en(1  + dx, y0 + 10, COLOR_CELESTE, ":###:============:###:");

    vga_texto_en(14, 19, 0x08, "Sistema suspendido  |  Pulsa Enter o Espacio para reanudar");

    /* Vaciar cualquier tecla residual antes de suspender */
    while (teclado_poll_key() != 0) {}

    /* Espera de bajo consumo con CPU detenida (hlt) entre interrupciones */
    while (1) {
        int k = teclado_poll_key();
        if (k == KEY_ENTER || k == ' ') break;
        reloj_hlt();
    }

    modo_suspendido = 0;
    cursor_init();
    fecha_hora_t fh;
    reloj_leer_rtc(&fh);
    audit_registrar(LOG_INFO, kernel_usuario_corto(), "RESUME", "Sistema reanudado tras suspension");
}

static int cmd_energia(int es_reboot) {
    if (fs_hay_cambios() && usuarios[usuario_activo].rol != ROL_INVITADO) {
        int dec = kconfirmar_energia(es_reboot);
        kclear();
        if (dec == 2) {
            kprint(es_reboot ? "Reinicio cancelado.\n" : "Suspensión cancelada.\n");
            return 0;
        }
        if (dec == 0 && fs_save() != 0) {
            /* Depuración: antes se reiniciaba aunque el guardado fallara
             * y se perdían los cambios. Ahora se cancela y se avisa. */
            kset_color(0x0C);
            kprint(es_reboot ? "No se pudo guardar: reinicio cancelado para no perder cambios.\n"
                             : "No se pudo guardar: suspensión cancelada para no perder cambios.\n");
            kset_color(0x07);
            return 0;
        }
    }

    if (!es_reboot) {
        audit_registrar(LOG_WARN, kernel_usuario_corto(), "SUSPEND", "Equipo suspendido (apagado suave)");
        pantalla_suspension();
        fs_reset_dir();
        teclado_hist_clear();
        pantalla_login();
        return 1;
    }

    audit_registrar(LOG_WARN, kernel_usuario_corto(), "REBOOT", "Reinicio solicitado");

    kclear();
    kprint_logo();
    kset_color(0x0E);
    kprint("  Reiniciando ARGOS OS...\n");
    kset_color(0x07);

    __asm__ volatile("cli");

    /* 1) Pulso de reset por controlador de teclado PS/2 (0x64 -> 0xFE) */
    for (int t = 0; t < 100000; t++) {
        if (!(inb(0x64) & 0x02)) break;
    }
    outb(0x64, 0xFE);

    /* 2) Respaldo: Fast Reset por puerto 0x92 */
    outb(0x92, (uint8_t)(inb(0x92) | 0x01));

    /* 3) Respaldo final: Triple Fault controlado cargando IDT vacia */
    struct __attribute__((packed)) { uint16_t lim; uint32_t base; } nula = { 0, 0 };
    __asm__ volatile("lidt %0; int $3" : : "m"(nula));

    for (;;) __asm__ volatile("hlt");
}

static int igual(const char *a, const char *b) {
    while (*a && *a == *b) { a++; b++; }
    return *a == *b;
}

static int prefijo_de(const char *str, const char *pre) {
    while (*pre) {
        if (*str++ != *pre++) return 0;
    }
    return 1;
}

void kernel_imprimir_prompt(void) {
    kset_color(0x0A);
    kprint(usuarios[usuario_activo].nombre_corto);
    kset_color(0x07);
    kprint("@");
    kset_color(COLOR_CELESTE);
    kprint("argos");
    kset_color(0x07);
    kprint(":");
    kset_color(0x0D);
    fs_pwd();
    kset_color(0x07);
    kprint("> ");
}

/* ==================== AUTOCOMPLETADO CON TAB ==================== */
static const char * const lista_comandos[] = {
    "2048", "agenda", "ahorcado", "apagar", "apps", "archivos", "autoguardado", "ayuda", "bd", "bloques",
    "buscar", "calc", "calculadora", "calendario", "cat", "cd", "chmod",
    "clear", "clip", "conversor", "convertir", "cp", "cronometro", "culebrita", "date", "descargar", "descargas", "df", "dns",
    "echo", "edit", "ejecutar", "find", "guardar", "help", "hora", "http",
    "inicio", "juegos", "kbd", "limpiar", "log", "logo", "logout", "ls",
    "mem", "menu", "mkdir", "monitor", "multitarea", "mv", "net", "ping", "pomodoro",
    "papelera", "proc", "ps", "pwd", "quantum", "reboot", "restaurar", "recordar", "recordatorios", "reiniciar", "rendimiento", "rma", "rme", "run",
    "save", "sched", "scholar", "servidor", "sh", "shutdown", "sleep", "snake", "stat",
    "suspend", "suspender", "sysinfo", "tareas", "teclado", "tema", "timer",
    "top", "touch", "tree", "tutorial", "uptime", "users", "usuarios", "web", "whoami", "write",
    "youtube", "yt"
};
#define NUM_COMANDOS ((int)(sizeof(lista_comandos) / sizeof(lista_comandos[0])))

int shell_autocompletar(char *destino, int *len, int *cur, int max_len) {
    const char *cands[64];
    int n_cands = 0;

    int ini = 0;
    while (ini < *len && destino[ini] == ' ') ini++;

    int ult_esp = -1;
    for (int i = ini; i < *len; i++) {
        if (destino[i] == ' ') ult_esp = i;
    }

    const char *token = (ult_esp == -1) ? (destino + ini) : (destino + ult_esp + 1);
    int tok_len = *len - (int)(token - destino);

    if (ult_esp == -1) {
        for (int i = 0; i < NUM_COMANDOS && n_cands < 64; i++) {
            if (prefijo_de(lista_comandos[i], token)) {
                cands[n_cands++] = lista_comandos[i];
            }
        }
    } else {
        char cmd_base[24];
        int cl = 0;
        for (int i = ini; i < *len && destino[i] != ' ' && cl < 23; i++) {
            cmd_base[cl++] = destino[i];
        }
        cmd_base[cl] = '\0';

        int arg_num = 0;
        int en_pal = 0;
        for (int i = ini; i < ult_esp + 1; i++) {
            if (destino[i] != ' ') {
                if (!en_pal) { arg_num++; en_pal = 1; }
            } else {
                en_pal = 0;
            }
        }

        if (arg_num == 1 && igual(cmd_base, "mem")) {
            static const char * const sub[2] = { "seg", "pag" };
            for (int i = 0; i < 2; i++)
                if (prefijo_de(sub[i], token)) cands[n_cands++] = sub[i];
        } else if (arg_num == 1 && igual(cmd_base, "proc")) {
            if (prefijo_de("demo", token)) cands[n_cands++] = "demo";
        } else if (arg_num == 1 && igual(cmd_base, "ps")) {
            if (prefijo_de("pcb", token)) cands[n_cands++] = "pcb";
        } else if (arg_num == 1 && igual(cmd_base, "date")) {
            if (prefijo_de("tz", token)) cands[n_cands++] = "tz";
        } else if (arg_num == 1 && igual(cmd_base, "log")) {
            static const char * const sub[2] = { "all", "clear" };
            for (int i = 0; i < 2; i++)
                if (prefijo_de(sub[i], token)) cands[n_cands++] = sub[i];
        } else if (arg_num == 1 && igual(cmd_base, "net")) {
            static const char * const sub[3] = { "info", "dhcp", "arp" };
            for (int i = 0; i < 3; i++)
                if (prefijo_de(sub[i], token)) cands[n_cands++] = sub[i];
        } else if (arg_num == 1 && igual(cmd_base, "kbd")) {
            static const char * const sub[3] = { "latam", "es", "us" };
            for (int i = 0; i < 3; i++)
                if (prefijo_de(sub[i], token)) cands[n_cands++] = sub[i];
        } else if (arg_num == 1 && igual(cmd_base, "scholar")) {
            static const char * const sub[2] = { "status", "gw" };
            for (int i = 0; i < 2; i++)
                if (prefijo_de(sub[i], token)) cands[n_cands++] = sub[i];
        } else if (arg_num == 1 && igual(cmd_base, "tema")) {
            static const char * const sub[3] = { "argos", "claro", "retro" };
            for (int i = 0; i < 3; i++)
                if (prefijo_de(sub[i], token)) cands[n_cands++] = sub[i];
        } else {
            int solo_dirs = igual(cmd_base, "cd") || igual(cmd_base, "rme");
            int solo_archs = igual(cmd_base, "cat") || igual(cmd_base, "edit") ||
                             igual(cmd_base, "rma") || igual(cmd_base, "clip") || igual(cmd_base, "run") || igual(cmd_base, "sh") || igual(cmd_base, "ejecutar") ||
                             (arg_num == 1 && (igual(cmd_base, "write") || igual(cmd_base, "cp")));
            n_cands = fs_listar_candidatos(token, solo_dirs, solo_archs, cands, 64);
        }
    }

    if (n_cands == 0) return 0;

    int lcp = 0;
    while (cands[0][lcp]) {
        char ch = cands[0][lcp];
        int todos = 1;
        for (int i = 1; i < n_cands; i++) {
            if (cands[i][lcp] != ch) { todos = 0; break; }
        }
        if (!todos) break;
        lcp++;
    }

    if (lcp > tok_len) {
        for (int i = tok_len; i < lcp && *len < max_len - 1; i++) {
            destino[(*len)++] = cands[0][i];
        }
        destino[*len] = '\0';
        *cur = *len;
        return 0;
    }

    if (n_cands > 1) {
        kputc('\n');
        kset_color(0x0B);
        int col = 0;
        for (int i = 0; i < n_cands; i++) {
            int l = largo_visible(cands[i]);
            if (col + l + 2 >= COLS) { kputc('\n'); col = 0; }
            kprint("  ");
            kprint(cands[i]);
            col += l + 2;
        }
        kset_color(0x07);
        kputc('\n');
        kernel_imprimir_prompt();
        return 1;
    }
    return 0;
}

static int es_char_usuario_valido(int k) {
    return (k >= 'a' && k <= 'z') || (k >= 'A' && k <= 'Z') ||
           (k >= '0' && k <= '9') || k == '_' || k == '-';
}

static void dibujar_logo_login(void) {
    vga_texto_en(11, 1,  COLOR_MORADO,  "..");
    vga_texto_en(10, 2,  COLOR_MORADO,  ":##:");
    vga_texto_en(9,  3,  COLOR_MORADO,  ":####:           T E C N O L Ó G I C O");
    vga_texto_en(8,  4,  COLOR_MORADO,  ":######:          U N I V E R S I T A R I O");
    vga_texto_en(7,  5,  COLOR_MORADO,  ":###::###:");
    vga_texto_en(6,  6,  COLOR_CELESTE, ":###:++:###:         ###   ####   ####   ###   ####");
    vga_texto_en(5,  7,  COLOR_CELESTE, ":###:++++:###:       #   #  #   # #      #   # #");
    vga_texto_en(4,  8,  COLOR_CELESTE, ":###:++##++:###:      #####  ####  #  ##  #   #  ###");
    vga_texto_en(3,  9,  COLOR_CELESTE, ":###:++####++:###:     #   #  #  #  #   #  #   #     #");
    vga_texto_en(2,  10, COLOR_CELESTE, ":###:++++++++++:###:    #   #  #   #  ####   ###  ####");
    vga_texto_en(1,  11, COLOR_CELESTE, ":###:============:###:");
}

/* Asistente visual para crear un nuevo usuario desde la pantalla de inicio
 * Devuelve el indice del usuario creado (>= 0), o -1 si se cancelo.
 */
static int pantalla_crear_usuario(void) {
    char u_corto[14]    = "";
    char u_completo[22] = "";
    char u_clave[22]    = "";
    char u_admin[22]    = "";
    int  len_c = 0, len_n = 0, len_p = 0, len_a = 0;
    int  rol_sel = 0; /* 0 = Usuario Comun, 1 = Invitado, 2 = Administrador */
    int  campo = 0;   /* 0=usuario, 1=nombre, 2=rol, 3=clave, 4=clave_admin (si rol==2), 5=boton crear */
    const char *err = "";

    static const char * const rol_txt[3] = {
        "Usuario Común (Lectura y escritura)",
        "Invitado (Solo lectura)",
        "Administrador (Todos los permisos)"
    };
    static const int rol_val[3] = { ROL_USUARIO, ROL_INVITADO, ROL_ADMIN };

    while (1) {
        int max_campos = (rol_sel == 2) ? 6 : 5;
        if (campo >= max_campos) campo = max_campos - 1;

        for (int i = 0; i < COLS * ROWS; i++) vga[i] = (0x07 << 8) | ' ';
        barra_titulo("ARGOS - CREAR NUEVO USUARIO");
        dibujar_logo_login();

        const int x0 = 9, y0 = 12, ancho = 62, alto = 12;
        vga_dibujar_caja(x0, y0, ancho, alto, 0x1F, 0x1B);
        vga_texto_en(x0 + 18, y0 + 1, 0x1E, "REGISTRO DE NUEVO USUARIO");

        /* Campo 0: Usuario corto */
        vga_texto_en(x0 + 3, y0 + 3, campo == 0 ? 0x1E : 0x1F, "1. Usuario    :");
        for (int i = 0; i < 16; i++) vga[(y0 + 3) * COLS + x0 + 19 + i] = ((campo == 0 ? 0x30 : 0x0F) << 8) | ' ';
        vga_texto_en(x0 + 19, y0 + 3, campo == 0 ? 0x30 : 0x0F, u_corto);
        vga_texto_en(x0 + 37, y0 + 3, 0x17, "(sin espacios)");

        /* Campo 1: Nombre visible */
        vga_texto_en(x0 + 3, y0 + 4, campo == 1 ? 0x1E : 0x1F, "2. Nombre     :");
        for (int i = 0; i < 22; i++) vga[(y0 + 4) * COLS + x0 + 19 + i] = ((campo == 1 ? 0x30 : 0x0F) << 8) | ' ';
        vga_texto_en(x0 + 19, y0 + 4, campo == 1 ? 0x30 : 0x0F, u_completo);
        vga_texto_en(x0 + 43, y0 + 4, 0x17, "(opcional)");

        /* Campo 2: Rol / permisos */
        vga_texto_en(x0 + 3, y0 + 5, campo == 2 ? 0x1E : 0x1F, "3. Permisos   :");
        for (int i = 0; i < 40; i++) vga[(y0 + 5) * COLS + x0 + 19 + i] = ((campo == 2 ? 0x30 : 0x1B) << 8) | ' ';
        vga_texto_en(x0 + 19, y0 + 5, campo == 2 ? 0x30 : 0x1B, "< ");
        vga_texto_en(x0 + 21, y0 + 5, campo == 2 ? 0x30 : 0x1F, rol_txt[rol_sel]);
        vga_texto_en(x0 + 57, y0 + 5, campo == 2 ? 0x30 : 0x1B, " >");

        /* Campo 3: Contraseña del nuevo usuario */
        vga_texto_en(x0 + 3, y0 + 6, campo == 3 ? 0x1E : 0x1F, "4. Contraseña :");
        for (int i = 0; i < 20; i++) vga[(y0 + 6) * COLS + x0 + 19 + i] = ((campo == 3 ? 0x30 : 0x0F) << 8) | ' ';
        for (int i = 0; i < len_p && i < 20; i++)
            vga[(y0 + 6) * COLS + x0 + 19 + i] = ((campo == 3 ? 0x30 : 0x0F) << 8) | '*';
        vga_texto_en(x0 + 40, y0 + 6, 0x17, "(vacío = sin clave)");

        int idx_btn = 4;
        if (rol_sel == 2) {
            idx_btn = 5;
            vga_texto_en(x0 + 3, y0 + 7, campo == 4 ? 0x1E : 0x1F, "5. Clave Admin:");
            for (int i = 0; i < 20; i++) vga[(y0 + 7) * COLS + x0 + 19 + i] = ((campo == 4 ? 0x30 : 0x0F) << 8) | ' ';
            for (int i = 0; i < len_a && i < 20; i++)
                vga[(y0 + 7) * COLS + x0 + 19 + i] = ((campo == 4 ? 0x30 : 0x0F) << 8) | '*';
            vga_texto_en(x0 + 40, y0 + 7, 0x17, "(autoriza admin)");
        }

        /* Boton confirmar */
        vga_texto_en(x0 + 18, y0 + 9, campo == idx_btn ? 0x30 : 0x1A, "  [  Crear y Guardar Usuario  ]  ");

        if (err[0]) {
            vga_texto_en(x0 + 3, y0 + 10, 0x1C, err);
        }

        vga_texto_en(4, 24, 0x08, "Tab/Arr/Abj: campo | Izq/Der: rol | Enter: siguiente/crear | ESC: cancelar");

        if (campo == 0) cursor_pos(x0 + 19 + len_c, y0 + 3);
        else if (campo == 1) cursor_pos(x0 + 19 + len_n, y0 + 4);
        else if (campo == 2) cursor_pos(x0 + 21, y0 + 5);
        else if (campo == 3) cursor_pos(x0 + 19 + len_p, y0 + 6);
        else if (rol_sel == 2 && campo == 4) cursor_pos(x0 + 19 + len_a, y0 + 7);
        else cursor_pos(x0 + 21, y0 + 9);

        int k = teclado_getkey();
        if (k == KEY_ESC) return -1;

        if (k == KEY_UP) {
            campo = (campo + max_campos - 1) % max_campos;
            err = "";
            continue;
        }
        if (k == KEY_DOWN || k == KEY_TAB) {
            campo = (campo + 1) % max_campos;
            err = "";
            continue;
        }

        if (campo == 2) {
            if (k == KEY_LEFT) { rol_sel = (rol_sel + 2) % 3; err = ""; continue; }
            if (k == KEY_RIGHT || k == ' ') { rol_sel = (rol_sel + 1) % 3; err = ""; continue; }
        }

        if (k == KEY_ENTER) {
            if (campo < idx_btn) {
                campo++;
                err = "";
                continue;
            }
            /* Validar y crear usuario */
            if (len_c < 2) {
                err = "Error: el nombre de usuario debe tener al menos 2 caracteres.";
                campo = 0;
                continue;
            }
            if (usuario_existe_corto(u_corto)) {
                err = "Error: ya existe un usuario con ese nombre.";
                campo = 0;
                continue;
            }
            if (num_usuarios >= MAX_USUARIOS) {
                err = "Error: límite máximo de 8 usuarios alcanzado.";
                continue;
            }
            if (rol_sel == 2 && !igual(u_admin, usuarios[0].clave)) {
                err = "Error: clave de Administrador incorrecta.";
                len_a = 0; u_admin[0] = '\0';
                campo = 4;
                continue;
            }

            const char *nom_vis = (len_n > 0) ? u_completo : u_corto;
            usuarios_agregar_mem(u_corto, nom_vis, u_clave, rol_val[rol_sel]);
            usuarios_guardar();
            audit_registrar(LOG_OK, "sistema", "USER_ADD", u_corto);
            return num_usuarios - 1;
        }

        if (k == KEY_BS) {
            if (campo == 0 && len_c > 0) u_corto[--len_c] = '\0';
            else if (campo == 1 && len_n > 0) u_completo[--len_n] = '\0';
            else if (campo == 3 && len_p > 0) u_clave[--len_p] = '\0';
            else if (rol_sel == 2 && campo == 4 && len_a > 0) u_admin[--len_a] = '\0';
            err = "";
        } else if (k >= 32 && k < 0x100) {
            if (campo == 0 && len_c < 12) {
                if (es_char_usuario_valido(k)) {
                    char ch = (char)k;
                    if (ch >= 'A' && ch <= 'Z') ch = (char)(ch + ('a' - 'A'));
                    u_corto[len_c++] = ch;
                    u_corto[len_c] = '\0';
                    err = "";
                } else {
                    err = "Solo letras, números, '_' o '-' (sin espacios).";
                }
            } else if (campo == 1 && len_n < 21 && k != '|') {
                u_completo[len_n++] = (char)k;
                u_completo[len_n] = '\0';
                err = "";
            } else if (campo == 3 && len_p < 20 && k != '|') {
                u_clave[len_p++] = (char)k;
                u_clave[len_p] = '\0';
                err = "";
            } else if (rol_sel == 2 && campo == 4 && len_a < 20) {
                u_admin[len_a++] = (char)k;
                u_admin[len_a] = '\0';
                err = "";
            }
        }
    }
}

/* Mejora 13: después de cada inicio de sesión, si es la primera vez de
 * ese usuario, se muestra el tutorial de bienvenida. */
static void pantalla_login_real(void);
/* Mejora 16: el servidor web no acepta archivos mientras se muestra el
 * inicio de sesión (todavía no se sabe quién va a entrar). */
static int sesion_abierta = 0;
int kernel_sesion_abierta(void) { return sesion_abierta; }

static void pantalla_login(void) {
    sesion_abierta = 0;
    pantalla_login_real();
    sesion_abierta = 1;
    tutorial_si_primera_vez(usuario_activo, usuarios[usuario_activo].nombre_completo);
}

static void pantalla_login_real(void) {
    int sel = 0;
    int scroll = 0;
    int pidiendo_clave = 0;
    char clave[32];
    int clen = 0;
    char aviso_msg[56] = "";
    int aviso_es_ok = 0;

    /* Depuración: al cerrar sesión se guardan los cambios pendientes.
     * Antes, si el administrador cambiaba a Invitado, sus cambios se
     * quedaban solo en RAM (el Invitado no puede guardar y el autoguardado
     * no corre en su sesión): al apagar la VM se perdían. */
    static int primera_vez = 1;
    if (!primera_vez && fs_hay_cambios() && fs_estado_disco() != -2 &&
        usuarios[usuario_activo].rol != ROL_INVITADO) {
        const char *err = 0;
        if (fs_save_silencioso(&err) == 0) {
            k_scpy(aviso_msg, "Cambios de la sesión anterior guardados.", sizeof(aviso_msg));
            aviso_es_ok = 1;
        }
    }
    primera_vez = 0;

    while (1) {
        int total_items = num_usuarios + 1; /* usuarios + "+ Crear nuevo usuario" */
        if (sel >= total_items) sel = total_items - 1;
        if (sel < scroll) scroll = sel;
        if (sel >= scroll + 5) scroll = sel - 4;

        for (int i = 0; i < COLS * ROWS; i++) vga[i] = (0x07 << 8) | ' ';
        barra_titulo("ARGOS - INICIO DE SESIÓN");
        dibujar_logo_login();

        const int x0 = 10, y0 = 12, ancho = 60, alto = 12;
        vga_dibujar_caja(x0, y0, ancho, alto, 0x1F, 0x1B);
        vga_texto_en(x0 + 17, y0 + 1, 0x1E, "INICIO DE SESIÓN DE USUARIO");

        for (int row = 0; row < 5 && (scroll + row) < total_items; row++) {
            int idx = scroll + row;
            int y = y0 + 3 + row;
            int is_sel = (idx == sel);
            uint8_t col = is_sel ? 0x30 : 0x1F;
            for (int x = x0 + 2; x < x0 + ancho - 2; x++) {
                vga[y * COLS + x] = (uint16_t)((col << 8) | ' ');
            }
            if (idx < num_usuarios) {
                vga_texto_en(x0 + 3, y, col, is_sel ? "> " : "  ");
                vga_texto_en(x0 + 5, y, col, usuarios[idx].nombre_completo);
                vga_texto_en(x0 + 29, y, is_sel ? 0x30 : 0x1B, "| ");
                vga_texto_en(x0 + 31, y, is_sel ? 0x30 : 0x17, usuarios[idx].desc_permisos);
            } else {
                vga_texto_en(x0 + 3, y, is_sel ? 0x30 : 0x1A, is_sel ? "> " : "  ");
                vga_texto_en(x0 + 5, y, is_sel ? 0x30 : 0x1A, "+ Crear nuevo usuario");
                vga_texto_en(x0 + 29, y, is_sel ? 0x30 : 0x1B, "| ");
                vga_texto_en(x0 + 31, y, is_sel ? 0x30 : 0x17,
                             num_usuarios < MAX_USUARIOS ? "Registrar cuenta" : "Límite (8/8)");
            }
        }

        if (scroll > 0) vga_texto_en(x0 + ancho - 3, y0 + 3, 0x1E, "^");
        if (scroll + 5 < total_items) vga_texto_en(x0 + ancho - 3, y0 + 7, 0x1E, "v");

        if (pidiendo_clave) {
            vga_texto_en(x0 + 4, y0 + 9, 0x1F, "Contraseña: ");
            for (int i = 0; i < 20; i++) {
                vga[(y0 + 9) * COLS + x0 + 16 + i] = (0x0F << 8) | ' ';
            }
            for (int i = 0; i < clen && i < 20; i++) {
                vga[(y0 + 9) * COLS + x0 + 16 + i] = (0x0F << 8) | '*';
            }
            cursor_pos(x0 + 16 + clen, y0 + 9);
        } else {
            vga_texto_en(x0 + 4, y0 + 9, 0x17, "Arr/Abj: elegir | Enter: ingresar | N: crear usuario");
            cursor_pos(x0 + 3, y0 + 3 + (sel - scroll));
        }

        if (aviso_msg[0]) {
            vga_texto_en(x0 + 4, y0 + 10, aviso_es_ok ? 0x1A : 0x1C, aviso_msg);
        }

        vga_texto_en(5, 24, 0x08, "Flechas Arr/Abj: elegir | Enter: entrar | N: nuevo usuario | ESC: cancelar");

        int k = teclado_getkey();
        if (!pidiendo_clave) {
            aviso_msg[0] = '\0';
            if (k == KEY_UP) {
                sel = (sel + total_items - 1) % total_items;
            } else if (k == KEY_DOWN) {
                sel = (sel + 1) % total_items;
            } else if (k == 'n' || k == 'N') {
                if (num_usuarios >= MAX_USUARIOS) {
                    k_scpy(aviso_msg, "Límite alcanzado: máximo 8 usuarios registrados.", sizeof(aviso_msg));
                    aviso_es_ok = 0;
                } else {
                    int nuevo = pantalla_crear_usuario();
                    if (nuevo >= 0) {
                        sel = nuevo;
                        k_scpy(aviso_msg, "¡Usuario creado y guardado! Pulsa Enter para entrar.", sizeof(aviso_msg));
                        aviso_es_ok = 1;
                    }
                }
            } else if (k == KEY_ENTER) {
                if (sel == num_usuarios) {
                    if (num_usuarios >= MAX_USUARIOS) {
                        k_scpy(aviso_msg, "Límite alcanzado: máximo 8 usuarios registrados.", sizeof(aviso_msg));
                        aviso_es_ok = 0;
                    } else {
                        int nuevo = pantalla_crear_usuario();
                        if (nuevo >= 0) {
                            sel = nuevo;
                            k_scpy(aviso_msg, "¡Usuario creado y guardado! Pulsa Enter para entrar.", sizeof(aviso_msg));
                            aviso_es_ok = 1;
                        }
                    }
                } else if (usuarios[sel].clave[0] == '\0') {
                    usuario_activo = sel;
                    fs_set_rol(usuarios[sel].rol);
                    audit_registrar(LOG_OK, usuarios[sel].nombre_corto, "LOGIN", "Inicio de sesion (sin clave)");
                    return;
                } else {
                    pidiendo_clave = 1;
                    clen = 0;
                    clave[0] = '\0';
                }
            }
        } else {
            if (k == KEY_ESC) {
                pidiendo_clave = 0;
                clen = 0;
                clave[0] = '\0';
                aviso_msg[0] = '\0';
            } else if (k == KEY_ENTER) {
                clave[clen] = '\0';
                if (igual(clave, usuarios[sel].clave)) {
                    usuario_activo = sel;
                    fs_set_rol(usuarios[sel].rol);
                    audit_registrar(LOG_OK, usuarios[sel].nombre_corto, "LOGIN", "Inicio de sesion exitoso");
                    return;
                } else {
                    audit_registrar(LOG_ALERT, usuarios[sel].nombre_corto, "LOGIN_FAIL", "Contrasena incorrecta");
                    k_scpy(aviso_msg, "Contraseña incorrecta. Intenta de nuevo.", sizeof(aviso_msg));
                    aviso_es_ok = 0;
                    clen = 0;
                    clave[0] = '\0';
                }
            } else if (k == KEY_BS) {
                if (clen > 0) {
                    clen--;
                    clave[clen] = '\0';
                }
            } else if (k >= 32 && k < 0x100 && clen < 20) {
                clave[clen++] = (char)k;
                clave[clen] = '\0';
                aviso_msg[0] = '\0';
            }
        }
    }
}

static void cmd_usuarios(void) {
    kset_color(0x0D);
    kprint("=== Usuarios registrados en ARGOS OS (");
    kprint_dec((uint32_t)num_usuarios);
    kprint("/");
    kprint_dec(MAX_USUARIOS);
    kprint(") ===\n");
    kset_color(0x0B);
    kprint("  USUARIO      NOMBRE                   PERMISOS              CLAVE\n");
    kset_color(0x07);
    for (int i = 0; i < num_usuarios; i++) {
        kprint(i == usuario_activo ? "> " : "  ");
        kset_color(i == usuario_activo ? 0x0A : 0x0F);
        kprint_pad(usuarios[i].nombre_corto, 13);
        kset_color(0x07);
        kprint_pad(usuarios[i].nombre_completo, 25);
        kprint_pad(usuarios[i].desc_permisos, 22);
        kset_color(usuarios[i].clave[0] ? 0x0E : 0x08);
        kprint(usuarios[i].clave[0] ? "Protegida\n" : "Sin clave\n");
        kset_color(0x07);
    }
    kset_color(0x08);
    kprint("  Para crear un usuario nuevo usa 'logout' y elige '+ Crear nuevo usuario'.\n");
    kset_color(0x07);
}

static void cmd_clip(const char *arg) {
    while (*arg == ' ') arg++;
    if (arg[0] == '\0') {
        int n = clip_largo();
        if (n == 0) {
            kprint("Portapapeles vacío. Usa Ctrl+C en la consola/editor o 'clip <archivo>'.\n");
            return;
        }
        kset_color(0x0B); kprint("Portapapeles ("); kprint_dec((uint32_t)n); kprint(" bytes):\n");
        kset_color(0x07);
        kprint(clip_obtener());
        kprint("\n");
        return;
    }
    if (igual(arg, "clear")) {
        clip_limpiar();
        kprint("Portapapeles vaciado.\n");
        return;
    }
    fs_copiar_a_clip(arg);
}

static void ayuda_linea(const char *cmd, const char *desc) {
    kprint("  ");
    kset_color(COLOR_CELESTE);
    kprint_pad(cmd, 19);
    kset_color(0x07);
    kprint(": ");
    kprint(desc);
    kprint("\n");
}

static void mostrar_ayuda(void) {
    kprint("Lista de comandos del sistema:\n");
    ayuda_linea("mkdir / cd / pwd", "Crea carpetas, navega rutas o muestra ruta actual");
    ayuda_linea("ls [ruta] / tree", "Lista archivos y árbol de directorios con permisos");
    ayuda_linea("touch / write / cat", "Crea archivo, escribe texto o muestra su contenido");
    ayuda_linea("edit <archivo>", "Editor: ^Z deshace, ^F busca, ^R reemplaza");
    ayuda_linea("cp / mv <or> <dst>", "Copia archivos (cp) o renombra/mueve (mv)");
    ayuda_linea("find/stat/df/bloques", "Busca, ficha de inodo, espacio y cadena FAT");
    ayuda_linea("chmod <modo> <nom>", "Cambia permisos (solo Administrador)");
    ayuda_linea("rma / rme <nombre>", "Envía a la Papelera un archivo (rma) o carpeta (rme)");
    ayuda_linea("papelera [restaurar|borrar|vaciar]", "Ver y recuperar lo borrado");
    ayuda_linea("save / autoguardado", "Guarda solo lo modificado; autoguardado [on|off|s]");
    ayuda_linea("date [tz] / uptime", "Reloj real CMOS/RTC y tics del timer PIT (IRQ0)");
    ayuda_linea("ps / proc demo", "Tabla PCB (ps [pcb <id>]) y cambio de contexto real");
    ayuda_linea("multitarea / quantum", "Round Robin real en vivo (estado | prueba) y su turno");
    ayuda_linea("sched [q] [ll,r..]", "Diagrama de Gantt y métricas FCFS, SJF y RR");
    ayuda_linea("mem / seg / pag", "Memoria: mem | mem seg | mem pag <m> <refs>");
    ayuda_linea("net [dhcp | arp]", "Estado de red e1000, DHCP y caché ARP");
    ayuda_linea("ping / dns / http", "ICMP, DNS y peticiones TCP/HTTP reales");
    ayuda_linea("scholar / web / servidor", "Académico, navegador y servidor web (puerto 80)");
    ayuda_linea("kbd / tema / clip", "Teclado, tema visual (argos/claro/retro) y clip");
    ayuda_linea("top / sysinfo / log", "Monitor en vivo (top), resumen y auditoría");
    ayuda_linea("run / echo / sleep", "Scripts .arg (run demo|<arch>), echo y pausa");
    ayuda_linea("cmd | filtro", "Tubería: buscar, contar, primeras, ultimas, ordenar, guardar");
    ayuda_linea("calc / agenda / timer", "Calculadora, calendario con tareas y Pomodoro");
    ayuda_linea("convertir 5 km mi", "Conversor de unidades (sin datos abre la pantalla)");
    ayuda_linea("bd crear/insertar/buscar", "Mini base de datos con tablas (bd ayuda)");
    ayuda_linea("recordar <min> <txt>", "Aviso en segundo plano (recordar 30s ..., recordatorios)");
    ayuda_linea("descargar <dir>", "Cola de descargas de fondo (descargas [ver|sem|pausa])");
    ayuda_linea("juegos / snake / 2048", "Juegos: Snake, 2048 y Ahorcado (ahorcado)");
    ayuda_linea("menu / archivos / salir", "Menú Fácil, Explorador, cerrar sesión o apagar");
    ayuda_linea("tutorial", "Vuelve a mostrar el tutorial de bienvenida");
    kset_color(0x08);
    kprint("  Alias español: ayuda, buscar, guardar, hora, teclado, limpiar, reiniciar.\n");
    kset_color(0x07);
}

static void mostrar_bienvenida(int estado_fs) {
    kclear();
    kprint_logo();
    if (estado_fs == 0) {
        kprint("Sistema de archivos TIC340FS cargado desde el disco ATA.\n");
    } else if (estado_fs == -2) {
        kprint("No se detectó disco ATA (IDE primario maestro): archivos solo en RAM.\n");
    } else if (estado_fs == -3) {
        /* Depuración: disco dañado (p. ej. apagado a mitad de un guardado) */
        kset_color(0x0E);
        kprint("Aviso: el disco tenía datos incompletos (¿se apagó mientras guardaba?).\n");
        kprint("Se recuperaron los archivos que se pudieron leer");
        if (fs_nodos_reparados_al_cargar() > 0) {
            kprint(" (");
            kprint_dec((uint32_t)fs_nodos_reparados_al_cargar());
            kprint(" elemento(s) corregido(s))");
        }
        kprint(".\n");
        kprint("Revisa tus archivos y usa 'guardar' para reparar el disco.\n");
        kset_color(0x07);
    } else {
        kprint("Disco sin formato previo. Usa 'save' para guardar en disco.\n");
    }
    if (net_tiene_ip()) {
        kprint("Red activa (Intel e1000): IP ");
        kset_color(0x0A); net_imprimir_ip(net_mi_ip()); kset_color(0x07);
        kprint("\n");
    }
    kprint("Sesión iniciada como: ");
    kset_color(0x0E);
    kprint(usuarios[usuario_activo].nombre_completo);
    kset_color(0x07);
    kprint(" (");
    kprint(usuarios[usuario_activo].desc_permisos);
    kprint(")\n");
    kprint("Consola lista. Escribe ");
    kset_color(COLOR_CELESTE);
    kprint("menu");
    kset_color(0x07);
    kprint(" para volver al Menú Fácil o ");
    kset_color(COLOR_CELESTE);
    kprint("ayuda");
    kset_color(0x07);
    kprint(" para comandos.\n\n");
}

static int requiere_arg(const char *arg, const char *uso) {
    if (*arg) return 1;
    kprint("Uso: ");
    kprint(uso);
    kprint("\n");
    return 0;
}

static int dividir_dos_args(char *arg, char **a1, char **a2) {
    if (!*arg) return 0;
    char *esp = arg;
    while (*esp && *esp != ' ') esp++;
    if (*esp != ' ') return 0;
    *esp = '\0';
    char *resto = esp + 1;
    while (*resto == ' ') resto++;
    if (!*resto) return 0;
    *a1 = arg;
    *a2 = resto;
    return 1;
}

static void cmd_tema(const char *arg) {
    while (*arg == ' ') arg++;
    if (!*arg) {
        kprint("Tema actual: "); kprint(kernel_tema_nombre()); kprint("\n");
        kprint("Uso: tema <argos | claro | retro>\n");
        return;
    }
    if (igual(arg, "argos")) kernel_set_tema(0);
    else if (igual(arg, "claro")) kernel_set_tema(1);
    else if (igual(arg, "retro")) kernel_set_tema(2);
    else { kprint("Uso: tema <argos | claro | retro>\n"); return; }
    kernel_guardar_prefs();
    barra_titulo("ARGOS - SISTEMA OPERATIVO");
    kprint("Tema actualizado y guardado: "); kprint(kernel_tema_nombre()); kprint("\n");
}

/* Mejora 10: papelera de reciclaje desde la consola */
static void cmd_papelera(const char *arg) {
    while (*arg == ' ') arg++;
    const char *err = 0;
    if (arg[0] == '\0') {
        static fs_papelera_item_t it[32];
        int n = fs_papelera_listar(it, 32);
        kset_color(0x0D); kprint("=== Papelera de reciclaje ===\n"); kset_color(0x07);
        if (n == 0) { kprint("  (vacía)\n"); return; }
        for (int i = 0; i < n; i++) {
            kset_color(it[i].tipo == NODO_DIR ? 0x0B : 0x0F);
            kprint("  "); kprint_pad(it[i].nombre, 26);
            kset_color(0x08); kprint(" venía de "); kprint(it[i].carpeta);
            if (it[i].tipo == NODO_DIR && it[i].elementos > 0) {
                kprint("  ("); kprint_dec((uint32_t)it[i].elementos); kprint(" dentro)");
            }
            kprint("\n");
        }
        kset_color(0x07);
        kprint("Uso: papelera restaurar <nombre> | papelera borrar <nombre> | papelera vaciar\n");
        return;
    }
    if (prefijo_de(arg, "restaurar ")) {
        char dest[80];
        if (fs_papelera_restaurar(arg + 10, dest, sizeof(dest), &err) == 0) {
            kset_color(0x0A); kprint("Recuperado en "); kprint(dest); kprint("\n"); kset_color(0x07);
            if (err) { kset_color(0x0E); kprint(err); kprint("\n"); kset_color(0x07); }
        } else { kprint("Error: "); kprint(err ? err : "no se pudo"); kprint("\n"); }
    } else if (prefijo_de(arg, "borrar ")) {
        if (fs_papelera_borrar(arg + 7, &err) == 0) kprint("Borrado para siempre.\n");
        else { kprint("Error: "); kprint(err ? err : "no se pudo"); kprint("\n"); }
    } else if (igual(arg, "vaciar")) {
        int n = fs_papelera_vaciar(&err);
        if (n >= 0) { kprint("Papelera vaciada: "); kprint_dec((uint32_t)n); kprint(" nodo(s) liberados.\n"); }
        else { kprint("Error: "); kprint(err ? err : "no se pudo"); kprint("\n"); }
    } else {
        kprint("Uso: papelera | papelera restaurar <nombre> | papelera borrar <nombre> | papelera vaciar\n");
    }
}

static void ejecutar_menu_interactivo(void) {
    while (1) {
        int acc = ui_menu_principal();
        if (acc == 0) {
            mostrar_bienvenida(fs_estado_disco());
            return;
        } else if (acc == 1) {
            audit_registrar(LOG_INFO, usuarios[usuario_activo].nombre_corto, "LOGOUT", "Sesion cerrada");
            fs_reset_dir();
            teclado_hist_clear();
            pantalla_login();
        } else if (acc == 2) {
            cmd_energia(1);
        } else if (acc == 3) {
            cmd_energia(0);
        }
    }
}

/* ==================== AUTOMATIZACION: ECHO, SLEEP Y SCRIPTS (.arg) ==================== */
static void ejecutar_comando(const char *linea_in);

static int  script_profundidad = 0;
static char script_buf[2][MAX_DATOS];

static void cmd_echo(const char *arg) {
    kprint(arg);
    kputc('\n');
}

static void cmd_sleep(const char *arg) {
    while (*arg == ' ') arg++;
    if (*arg < '0' || *arg > '9') {
        kprint("Uso: sleep <segundos 1..30>\n");
        return;
    }
    uint32_t seg = 0;
    while (*arg >= '0' && *arg <= '9') {
        seg = seg * 10u + (uint32_t)(*arg - '0');
        arg++;
    }
    if (seg < 1u || seg > 30u) {
        kprint("Error: sleep admite entre 1 y 30 segundos.\n");
        return;
    }
    uint32_t meta = seg * PIT_HZ;
    uint32_t t0 = reloj_ticks();
    teclado_senal_armar();              /* Mejora 2: Esc corta la pausa */
    while ((reloj_ticks() - t0) < meta) {
        if (teclado_senal_recibida()) {
            kset_color(0x0E); kprint("(pausa cancelada con Esc)\n"); kset_color(0x07);
            break;
        }
        reloj_hlt();
    }
    teclado_senal_desarmar();
}

static void ejecutar_buffer_script(const char *nombre, const char *buf, int len) {
    int num_linea = 0;
    int ejecutadas = 0;
    int abortado = 0;
    int i = 0;

    kset_color(0x0D);
    kprint("=== Ejecutando script: "); kprint(nombre); kprint(" ===\n");
    kset_color(0x08); kprint("(Esc para detenerlo)\n");
    kset_color(0x07);
    teclado_senal_armar();              /* Mejora 2 */

    while (i < len) {
        int j = i;
        while (j < len && buf[j] != '\n') j++;
        int llen = j - i;
        if (llen > 0 && buf[i + llen - 1] == '\r') llen--;
        num_linea++;

        char cmd_ln[128];
        int p = 0;
        int k_idx = i;
        while (k_idx < i + llen && (buf[k_idx] == ' ' || buf[k_idx] == '\t')) k_idx++;
        while (k_idx < i + llen && p < 127) cmd_ln[p++] = buf[k_idx++];
        while (p > 0 && (cmd_ln[p - 1] == ' ' || cmd_ln[p - 1] == '\t')) p--;
        cmd_ln[p] = '\0';
        i = j + 1;

        if (cmd_ln[0] == '\0' || cmd_ln[0] == '#') continue;

        if (teclado_senal_recibida()) {   /* Mejora 2: Esc detiene el script */
            abortado = 1;
            break;
        }

        int silencioso = 0;
        const char *real_cmd = cmd_ln;
        if (cmd_ln[0] == '@') {
            silencioso = 1;
            real_cmd = cmd_ln + 1;
            while (*real_cmd == ' ') real_cmd++;
            if (!*real_cmd) continue;
        }

        if (!silencioso) {
            kset_color(0x08);
            kprint("[L"); kprint_dec((uint32_t)num_linea); kprint("] > ");
            kset_color(COLOR_CELESTE);
            kprint(real_cmd);
            kset_color(0x07);
            kputc('\n');
        }

        ejecutar_comando(real_cmd);
        ejecutadas++;
    }

    if (teclado_senal_recibida()) abortado = 1;   /* Esc durante la última línea */
    teclado_senal_desarmar();
    if (abortado) {
        kset_color(0x0E);
        kprint("=== Script interrumpido con ESC tras ");
        kprint_dec((uint32_t)ejecutadas);
        kprint(" comando(s) ===\n");
    } else {
        kset_color(0x0A);
        kprint("=== Script finalizado (");
        kprint_dec((uint32_t)ejecutadas);
        kprint(" comando(s) ejecutado(s)) ===\n");
    }
    kset_color(0x07);
}

static void cmd_run(const char *arg) {
    while (*arg == ' ') arg++;
    if (!*arg) {
        kprint("Uso: run <archivo.arg>  |  run demo  (ejecuta comandos por lotes)\n");
        kset_color(0x08);
        kprint("  Tip: crea scripts con 'edit tarea.arg', comenta con '#' y silencia con '@'.\n");
        kset_color(0x07);
        return;
    }
    if (script_profundidad >= 2) {
        kset_color(0x0C);
        kprint("Error: límite de anidamiento de scripts alcanzado (máx. 2 niveles).\n");
        kset_color(0x07);
        return;
    }

    if (igual(arg, "demo") || igual(arg, "ejemplo")) {
        static const char demo_txt[] =
            "# Demostracion automatica de ARGOS OS v8.10 (Feria Campus Sur)\n"
            "@echo --- DEMO AUTOMATICA ARGOS OS (TIC340) ---\n"
            "whoami\n"
            "date\n"
            "uptime\n"
            "df\n"
            "net\n"
            "tree\n"
            "@echo Fin de la demostracion. Prueba 'top' para el monitor en vivo.\n";
        int dlen = 0;
        while (demo_txt[dlen]) dlen++;
        if (fs_get_rol() != ROL_INVITADO) {
            const char *err = 0;
            fs_guardar_silencioso("demo.arg", demo_txt, &err);
        }
        script_profundidad++;
        audit_registrar(LOG_INFO, usuarios[usuario_activo].nombre_corto, "SCRIPT_RUN", "demo.arg");
        ejecutar_buffer_script("demo.arg", demo_txt, dlen);
        script_profundidad--;
        return;
    }

    int slot = script_profundidad;
    int n = fs_leer_archivo_buf(arg, script_buf[slot], MAX_DATOS);
    if (n == -1) {
        kprint("Error: script '"); kprint(arg); kprint("' no encontrado en el directorio actual.\n");
        return;
    }
    if (n == -2) {
        kprint("Permiso denegado: el script no tiene permiso de lectura (r).\n");
        return;
    }

    script_profundidad++;
    audit_registrar(LOG_INFO, usuarios[usuario_activo].nombre_corto, "SCRIPT_RUN", arg);
    ejecutar_buffer_script(arg, script_buf[slot], n);
    script_profundidad--;
}

void kernel_ejecutar_script_ui(const char *nombre) {
    kclear();
    cmd_run(nombre);
    kprint("\n");
    kset_color(0x0E);
    kprint("Pulsa cualquier tecla para volver al Explorador de Archivos...");
    kset_color(0x07);
    teclado_getkey();
}

static void ejecutar_comando_simple(const char *linea_in);

/* Mejora 5: si la línea tiene "|" se ejecuta como tubería. */
static void ejecutar_comando(const char *linea_in) {
    if (tuberia_hay(linea_in)) tuberia_ejecutar(linea_in, ejecutar_comando_simple);
    else ejecutar_comando_simple(linea_in);
}

static void ejecutar_comando_simple(const char *linea_in) {
    char linea[128];
    int li = 0;
    while (linea_in[li] && li < 127) { linea[li] = linea_in[li]; li++; }
    linea[li] = '\0';

    char *p = linea;
    while (*p == ' ') p++;
    if (!*p) return;

    char *cmd = p;
    while (*p && *p != ' ') p++;
    if (*p == ' ') *p++ = '\0';
    while (*p == ' ') p++;
    char *arg = p;

    if (igual(cmd, "mkdir")) {
        if (requiere_arg(arg, "mkdir <dir>")) fs_mkdir(arg);
    }
    else if (igual(cmd, "cd")) {
        if (requiere_arg(arg, "cd <dir>")) fs_cd(arg);
    }
    else if (igual(cmd, "pwd")) {
        fs_pwd();
        kprint("\n");
    }
    else if (igual(cmd, "touch")) {
        if (requiere_arg(arg, "touch <archivo>")) fs_touch(arg);
    }
    else if (igual(cmd, "cat")) {
        if (requiere_arg(arg, "cat <archivo>")) fs_cat(arg);
    }
    else if (igual(cmd, "edit")) {
        if (requiere_arg(arg, "edit <archivo>")) fs_edit(arg);
    }
    else if (igual(cmd, "cp") || igual(cmd, "mv")) {
        int es_cp = igual(cmd, "cp");
        char *a1 = 0, *a2 = 0;
        if (dividir_dos_args(arg, &a1, &a2)) {
            if (es_cp) fs_cp(a1, a2);
            else fs_mv(a1, a2);
        } else {
            kprint(es_cp ? "Uso: cp <origen> <destino | dir>\n"
                         : "Uso: mv <origen> <nuevo_nombre | dir>\n");
        }
    }
    else if (igual(cmd, "find")) {
        if (requiere_arg(arg, "find <texto>")) fs_find(arg);
    }
    else if (igual(cmd, "stat")) {
        if (requiere_arg(arg, "stat <archivo | dir>")) fs_stat(arg);
    }
    else if (igual(cmd, "bloques")) fs_cmd_bloques(arg);   /* Mejora 6 */
    else if (igual(cmd, "df")) {
        fs_df();
    }
    else if (igual(cmd, "rma")) {
        if (requiere_arg(arg, "rma <archivo>")) fs_rma(arg);
    }
    else if (igual(cmd, "rme")) {
        if (requiere_arg(arg, "rme <directorio>")) fs_rme(arg);
    }
    else if (igual(cmd, "write") || igual(cmd, "chmod")) {
        int es_chmod = igual(cmd, "chmod");
        char *a1 = 0, *a2 = 0;
        if (dividir_dos_args(arg, &a1, &a2)) {
            if (es_chmod) fs_chmod(a1, a2);
            else fs_write(a1, a2);
        } else {
            kprint(es_chmod ? "Uso: chmod <modo> <archivo/dir> (ej: chmod 644 nota.txt)\n"
                            : "Uso: write <archivo> <texto>\n");
        }
    }
    else if (igual(cmd, "ls")) fs_ls(arg);
    else if (igual(cmd, "tree")) fs_tree(-1, 0);
    else if (igual(cmd, "echo")) cmd_echo(arg);
    else if (igual(cmd, "sleep")) cmd_sleep(arg);
    else if (igual(cmd, "run") || igual(cmd, "sh") || igual(cmd, "ejecutar")) cmd_run(arg);
    else if (igual(cmd, "top") || igual(cmd, "monitor")) { if (igual(arg, "facil") || igual(arg, "windows")) monitor_admin_tareas(); else monitor_top(); kclear(); }
    else if (igual(cmd, "rendimiento")) { monitor_admin_tareas(); kclear(); }
    else if (igual(cmd, "menu") || igual(cmd, "inicio")) ejecutar_menu_interactivo();
    else if (igual(cmd, "archivos")) { ui_explorador_archivos(); kclear(); }
    else if (igual(cmd, "apps")) { apps_menu(); kclear(); }
    else if (igual(cmd, "calc") || igual(cmd, "calculadora")) apps_cmd_calc(arg);
    else if (igual(cmd, "agenda") || igual(cmd, "calendario") || igual(cmd, "tareas")) { apps_agenda(); kclear(); }
    else if (igual(cmd, "timer") || igual(cmd, "pomodoro") || igual(cmd, "cronometro")) { apps_timer(); kclear(); }
    else if (igual(cmd, "juegos")) { juegos_menu(); kclear(); }
    else if (igual(cmd, "snake") || igual(cmd, "culebrita")) { juegos_snake(); kclear(); }
    else if (igual(cmd, "2048")) { juegos_2048(); kclear(); }
    else if (igual(cmd, "ahorcado")) { juegos_ahorcado(); kclear(); }
    else if (igual(cmd, "save") || igual(cmd, "guardar")) fs_save();
    else if (igual(cmd, "autoguardado") || igual(cmd, "autosave")) fs_cmd_autoguardado(arg);
    else if (igual(cmd, "recordar") || igual(cmd, "recordatorios") || igual(cmd, "alarma")) recordatorio_cmd(arg);
    else if (igual(cmd, "date") || igual(cmd, "hora")) reloj_cmd_date(arg);
    else if (igual(cmd, "uptime")) reloj_cmd_uptime();
    else if (igual(cmd, "ps")) proc_cmd_ps(arg);
    else if (igual(cmd, "proc")) {
        if (igual(arg, "demo")) proc_cmd_demo();
        else kprint("Uso: proc demo\n");
    }
    else if (igual(cmd, "sched")) proc_cmd_sched(arg);
    else if (igual(cmd, "multitarea")) multitarea_cmd(arg);           /* Mejora 17 */
    else if (igual(cmd, "quantum")) multitarea_cmd_quantum(arg);      /* Mejora 17 */
    else if (igual(cmd, "net")) net_cmd_net(arg);
    else if (igual(cmd, "ping")) net_cmd_ping(arg);
    else if (igual(cmd, "dns")) net_cmd_dns(arg);
    else if (igual(cmd, "http")) net_cmd_http(arg);
    else if (igual(cmd, "scholar") || igual(cmd, "buscar")) scholar_cmd(arg);
    else if (igual(cmd, "yt") || igual(cmd, "youtube")) youtube_cmd(arg);
    else if (igual(cmd, "web") || igual(cmd, "navegador")) navegador_cmd(arg);   /* Modulo 10 */
    else if (igual(cmd, "servidor")) servidor_web_cmd(arg);   /* Modulo 11 */
    else if (igual(cmd, "descargas")) descargas_cmd(arg);     /* Mejora 9 */
    else if (igual(cmd, "papelera")) cmd_papelera(arg);       /* Mejora 10 */
    else if (igual(cmd, "tutorial")) { tutorial_mostrar(usuarios[usuario_activo].nombre_completo); kclear(); }   /* Mejora 13 */
    else if (igual(cmd, "convertir") || igual(cmd, "conversor")) apps_cmd_convertir(arg);   /* Mejora 11 */
    else if (igual(cmd, "restaurar")) {                       /* Mejora 10: atajo */
        char a2[80] = "restaurar ";
        int p = 10;
        for (int i = 0; arg[i] && p < 78; i++) a2[p++] = arg[i];
        a2[p] = '\0';
        cmd_papelera(a2);
    }
    else if (igual(cmd, "descargar")) descargar_cmd(arg);     /* Mejora 9 */
    else if (igual(cmd, "bd")) bd_cmd(arg);                   /* Mejora 7 */
    else if (igual(cmd, "kbd") || igual(cmd, "teclado")) teclado_cmd_kbd(arg);
    else if (igual(cmd, "tema")) cmd_tema(arg);
    else if (igual(cmd, "clip")) cmd_clip(arg);
    else if (igual(cmd, "sysinfo")) cmd_sysinfo();
    else if (igual(cmd, "log")) audit_cmd_log(arg, usuarios[usuario_activo].rol);
    else if (igual(cmd, "reboot") || igual(cmd, "reiniciar")) cmd_energia(1);
    else if (igual(cmd, "shutdown") || igual(cmd, "apagar") || igual(cmd, "suspender") || igual(cmd, "suspend")) { if (cmd_energia(0)) ejecutar_menu_interactivo(); }
    else if (igual(cmd, "usuarios") || igual(cmd, "users")) cmd_usuarios();
    else if (igual(cmd, "logo")) { kclear(); kprint_logo(); }
    else if (igual(cmd, "mem")) mem_comando(arg);
    else if (igual(cmd, "clear") || igual(cmd, "limpiar")) kclear();
    else if (igual(cmd, "help") || igual(cmd, "ayuda")) mostrar_ayuda();
    else if (igual(cmd, "whoami")) {
        kprint("Usuario: ");
        kprint(usuarios[usuario_activo].nombre_completo);
        kprint(" (");
        kprint(usuarios[usuario_activo].nombre_corto);
        kprint(") | Permisos: ");
        kprint(usuarios[usuario_activo].desc_permisos);
        kprint("\n");
    }
    else if (igual(cmd, "logout") || igual(cmd, "salir")) {
        audit_registrar(LOG_INFO, usuarios[usuario_activo].nombre_corto, "LOGOUT", "Sesion cerrada");
        fs_reset_dir();
        teclado_hist_clear();
        pantalla_login();
        ejecutar_menu_interactivo();
    }
    else kprint("Comando no reconocido. Escribe 'help' para ver la ayuda.\n");
}

void kernel_main(uint32_t magic, uint32_t mbi_dir) {
    uint32_t ram_kb = 0;
    if (magic == 0x2BADB002u) {
        const uint32_t *mbi = (const uint32_t *)mbi_dir;
        if (mbi[0] & 1) ram_kb = mbi[2] + 1024;
    }
    vga_fuente_tildes();
    cursor_init();
    gdt_init();
    idt_init();
    paginacion_init(ram_kb);
    recordatorio_init();   /* Mejora 4: antes de que arranque la IRQ0 */
    reloj_init();
    proc_init();
    audit_init();

    int estado_fs = fs_init();
    usuarios_cargar();
    if (fs_tiene_prefs_guardadas()) {
        uint8_t pk = 0, pt = 0; int8_t ptz = 0;
        fs_obtener_prefs(&pk, &ptz, &pt);
        teclado_set_layout((int)pk);
        reloj_set_tz((int)ptz);
        kernel_set_tema((int)pt);
    }
    kclear();
    kprint("Iniciando hardware de red (PCI + Intel e1000 + DHCP)...\n");
    net_init();
    scholar_init();
    multitarea_init();     /* Mejora 17: desde aquí el reloj reparte la CPU */
    descargas_init();      /* Mejora 9: semáforos y proceso consumidor */
    audit_registrar(LOG_INFO, "sistema", "ARRANQUE",
                    estado_fs == 0 ? "Kernel listo + TIC340FS ATA" :
                    (estado_fs == -3 ? "TIC340FS recuperado tras daños" : "Kernel listo (FS en RAM)"));

    pantalla_login();
    ejecutar_menu_interactivo();

    char linea[128];
    while (1) {
        recordatorio_mostrar_pendientes();   /* Mejora 4 */
        kernel_imprimir_prompt();
        teclado_readline(linea, sizeof(linea));
        ejecutar_comando(linea);
    }
}
