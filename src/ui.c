/*
 * Modulo 8 (Bloque 1): Gestion de Archivos Completa en Modo Facil + Temas y Preferencias
 *  - Menu Principal con opcion "Crear Archivo o Carpeta"
 *  - Explorador Visual completo: Abrir, Nuevo archivo (N), Nueva carpeta (C/K),
 *    Renombrar (R), Copiar (P), Mover con selector de carpetas (M),
 *    Buscar texto interactivo (B), Eliminar (D) y Guardar en disco (G)
 *  - Ajustes persistentes en disco ATA: Teclado, Zona Horaria, Tema Visual e Internet
 */
#include <stdint.h>
#include "ui.h"
#include "fs.h"
#include "teclado.h"
#include "net.h"
#include "scholar.h"
#include "reloj.h"
#include "mem.h"
#include "proc.h"
#include "audit.h"
#include "apps.h"
#include "juegos.h"
#include "youtube.h"
#include "navegador.h"
#include "servidor_web.h"
#include "descargas.h"
#include "tutorial.h"

#define COLS 80
#define MAX_HITS_UI 32

extern void kprint(const char *s);
extern void kputc(char c);
extern void kset_color(uint8_t c);
extern void kprint_dec(uint32_t v);
extern void kclear(void);
extern void kvga_texto_en(int x, int y, uint8_t color, const char *s);
extern void kvga_dibujar_caja(int x0, int y0, int ancho, int alto, uint8_t fondo, uint8_t borde);
extern void kvga_barra_titulo(const char *t);
extern void kvga_limpiar_area(int y_ini, int y_fin, uint8_t color);
extern void kvga_poner(int x, int y, uint8_t color, uint8_t glifo);
extern void kset_cursor(int x, int y);
extern const char *kernel_usuario_nombre_completo(void);
extern const char *kernel_usuario_desc_permisos(void);
extern void kernel_mostrar_sysinfo(void);
extern void kernel_guardar_prefs(void);
extern void kernel_ejecutar_script_ui(const char *nombre);

extern int         kernel_get_tema(void);
extern void        kernel_set_tema(int t);
extern const char *kernel_tema_nombre(void);
extern uint8_t     kcol_fondo(void);
extern uint8_t     kcol_barra(void);
extern uint8_t     kcol_caja(void);
extern uint8_t     kcol_borde(void);
extern uint8_t     kcol_caja_tit(void);
extern uint8_t     kcol_caja_ten(void);
extern uint8_t     kcol_sel(void);
extern uint8_t     kcol_acento(void);
extern uint8_t     kcol_titulo(void);
extern uint8_t     kcol_ok(void);
extern uint8_t     kcol_aviso(void);
extern uint8_t     kcol_tenue(void);
extern uint8_t     kcol_dato(void);

static fs_item_t     exp_items[MAX_NODOS];
static fs_find_hit_t find_hits[MAX_HITS_UI];
static char          visor_buf[MAX_ARCHIVO];   /* Mejora 6: hasta 32 KB */

static int u_slen(const char *s) { int n = 0; while (s[n]) n++; return n; }

static int u_igual(const char *a, const char *b) {
    while (*a && *a == *b) { a++; b++; }
    return *a == *b;
}

static void u_scpy(char *d, const char *s, int max) {
    int i = 0;
    while (i < max - 1 && s && s[i]) { d[i] = s[i]; i++; }
    d[i] = '\0';
}

static void u_uint_str(uint32_t v, char *out) {
    char tmp[12];
    int n = 0;
    do { tmp[n++] = (char)('0' + (v % 10)); v /= 10; } while (v);
    for (int i = 0; i < n; i++) out[i] = tmp[n - 1 - i];
    out[n] = '\0';
}

static void u_ip_str(uint32_t ip, char *out) {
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

static void barra_inferior(const char *texto, int es_aviso) {
    uint8_t col_bg = kcol_barra();
    uint8_t col_fg = es_aviso ? ((uint8_t)((col_bg & 0xF0) | 0x0E)) : col_bg;
    if (kernel_get_tema() == 2 && es_aviso) col_fg = 0x2F;
    char vacio[81];
    for (int i = 0; i < COLS; i++) vacio[i] = ' ';
    vacio[COLS] = '\0';
    kvga_texto_en(0, 24, col_bg, vacio);
    kvga_texto_en(1, 24, col_fg, texto);
}

static int popup_entrada(const char *titulo, const char *etiqueta, char *buf, int max_len) {
    int len = u_slen(buf);
    int cur = len;
    const int x0 = 9, y0 = 9, ancho = 62, alto = 7;

    while (1) {
        kvga_dibujar_caja(x0, y0, ancho, alto, kcol_caja(), kcol_borde());
        kvga_texto_en(x0 + 3, y0 + 1, kcol_caja_tit(), titulo);
        kvga_texto_en(x0 + 3, y0 + 3, kcol_caja(), etiqueta);

        int fx = x0 + 3 + u_slen(etiqueta);
        int fw = (x0 + ancho - 3) - fx;
        if (fw > 40) fw = 40;
        char vacio[42];
        for (int i = 0; i < fw; i++) vacio[i] = ' ';
        vacio[fw] = '\0';
        kvga_texto_en(fx, y0 + 3, 0x0F, vacio);

        int vs = (cur >= fw) ? (cur - fw + 1) : 0;
        char vis[42];
        int vn = 0;
        for (int i = vs; i < len && vn < fw; i++) vis[vn++] = buf[i];
        vis[vn] = '\0';
        kvga_texto_en(fx, y0 + 3, 0x0F, vis);

        kvga_texto_en(x0 + 3, y0 + 5, kcol_caja_ten(), "Enter: aceptar  |  ESC: cancelar");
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

/* Depuración: crear/abrir un archivo desde el Modo Fácil.
 * Antes, si el nombre tenía espacios ("mi tarea.txt") o había otro
 * problema, fs_edit() escribía el error en la consola y el menú lo tapaba
 * al redibujarse: el usuario no veía nada. Ahora los espacios se cambian
 * por '_' y, si aun así falla, el motivo se muestra en la barra inferior. */
static void ui_editar_archivo_nuevo(char *nom, char *aviso, int aviso_max) {
    int cambiados = 0;
    for (int i = 0; nom[i]; i++) {
        if (nom[i] == ' ' || nom[i] == '/') { nom[i] = '_'; cambiados = 1; }
    }
    if (fs_edit(nom) != 0) {
        u_scpy(aviso, "No se pudo abrir: ese nombre es una carpeta o el archivo está protegido.", aviso_max);
    } else if (cambiados) {
        u_scpy(aviso, "Los espacios del nombre se cambiaron por '_'.", aviso_max);
    }
}

static int popup_confirmar(const char *pregunta, const char *detalle) {
    int op = 0; /* 0 = No (seguro por defecto), 1 = Si */
    const int x0 = 13, y0 = 8, ancho = 54, alto = 9;

    while (1) {
        kvga_dibujar_caja(x0, y0, ancho, alto, kcol_caja(), kcol_borde());
        kvga_texto_en(x0 + 4, y0 + 2, kcol_caja_tit(), pregunta);
        kvga_texto_en(x0 + 4, y0 + 3, kcol_caja(), detalle);

        kvga_texto_en(x0 + 12, y0 + 5, op == 1 ? kcol_sel() : kcol_caja_ten(), "  [  Sí  ]  ");
        kvga_texto_en(x0 + 28, y0 + 5, op == 0 ? kcol_sel() : kcol_caja_ten(), "  [  No  ]  ");
        kvga_texto_en(x0 + 5, y0 + 7, kcol_caja_ten(), "Flechas Izq/Der: elegir | Enter: aceptar");
        kset_cursor(op == 1 ? x0 + 17 : x0 + 33, y0 + 5);

        int k = teclado_getkey();
        if (k == KEY_LEFT || k == KEY_RIGHT || k == KEY_TAB) op = !op;
        else if (k == KEY_ENTER) return op;
        else if (k == KEY_ESC) return 0;
    }
}

/* Selector simple de 2 opciones para "Crear Archivo o Carpeta"
 * Devuelve: 1 = Archivo, 2 = Carpeta, 0 = Cancelar
 */
static int popup_elegir_crear(void) {
    int op = 0;
    const int x0 = 12, y0 = 8, ancho = 56, alto = 9;

    while (1) {
        kvga_dibujar_caja(x0, y0, ancho, alto, kcol_caja(), kcol_borde());
        kvga_texto_en(x0 + 16, y0 + 2, kcol_caja_tit(), "¿QUÉ DESEAS CREAR?");
        kvga_texto_en(x0 + 6, y0 + 3, kcol_caja(), "Elige: escribir una nota o crear una carpeta");

        kvga_texto_en(x0 + 6,  y0 + 5, op == 0 ? kcol_sel() : kcol_caja_ten(), " [ 1. Archivo .txt ] ");
        kvga_texto_en(x0 + 31, y0 + 5, op == 1 ? kcol_sel() : kcol_caja_ten(), " [ 2. Nueva Carpeta ] ");
        kvga_texto_en(x0 + 7, y0 + 7, kcol_caja_ten(), "Flechas Izq/Der o 1/2 | Enter: elegir | ESC");
        kset_cursor(op == 0 ? x0 + 9 : x0 + 34, y0 + 5);

        int k = teclado_getkey();
        if (k == KEY_LEFT || k == KEY_RIGHT || k == KEY_TAB) op = !op;
        else if (k == '1') return 1;
        else if (k == '2') return 2;
        else if (k == KEY_ENTER) return op + 1;
        else if (k == KEY_ESC) return 0;
    }
}

/* ---------- Visor de solo lectura (para Invitado o archivos protegidos) ---------- */
static void visor_archivo_lectura(const char *nombre) {
    int n = fs_leer_archivo_buf(nombre, visor_buf, sizeof(visor_buf));
    if (n < 0) return;

    int scroll = 0;
    const char *aviso = "";
    while (1) {
        kvga_barra_titulo("VISOR DE DOCUMENTO (SOLO LECTURA)");
        kvga_limpiar_area(1, 23, kcol_fondo());

        kvga_texto_en(1, 1, kcol_acento(), "Archivo: ");
        kvga_texto_en(10, 1, kcol_dato(), nombre);
        char bstr[16];
        u_uint_str((uint32_t)n, bstr);
        kvga_texto_en(44, 1, kcol_tenue(), "| Tamaño: ");
        kvga_texto_en(54, 1, kcol_fondo(), bstr);
        kvga_texto_en(54 + u_slen(bstr), 1, kcol_fondo(), " bytes");

        int r = 0, c = 0;
        for (int i = 0; i < n; i++) {
            char ch = visor_buf[i];
            if (ch == '\n') { r++; c = 0; continue; }
            if (r >= scroll && r < scroll + 20) {
                char s2[2] = { ch, '\0' };
                kvga_texto_en(1 + c, 3 + (r - scroll), kcol_fondo(), s2);
            }
            c++;
            if (c >= 78) { r++; c = 0; }
        }
        int total_lineas = r + 1;

        if (aviso[0]) {
            barra_inferior(aviso, 1);
            aviso = "";
        } else {
            barra_inferior("Arr/Abj/RePág/AvPág: Desplazar | C: Copiar todo | ESC: Volver", 0);
        }
        kset_cursor(1, 1);

        int k = teclado_getkey();
        if (k == KEY_ESC || k == 'q' || k == 'Q') break;
        else if (k == KEY_UP && scroll > 0) scroll--;
        else if (k == KEY_DOWN && scroll + 20 < total_lineas) scroll++;
        else if (k == KEY_PGUP) { scroll -= 10; if (scroll < 0) scroll = 0; }
        else if (k == KEY_PGDN) {
            scroll += 10;
            if (scroll + 20 >= total_lineas) scroll = (total_lineas > 20) ? (total_lineas - 20) : 0;
        }
        else if (k == 'c' || k == 'C' || k == KEY_CTRL_C) {
            if (n > 0) {
                clip_copiar(visor_buf, n);
                aviso = "Contenido copiado al portapapeles (usa Ctrl+V)";
            }
        }
    }
}

/* ---------- Selector visual de carpeta destino para Mover (M) ---------- */
static int popup_elegir_destino_mover(const char *origen, int en_raiz,
                                      const fs_item_t *items, int cnt,
                                      char *dest_out, int max_out) {
    const char *dests[34];
    const char *etiquetas[34];
    char lbl_sub[32][42];
    int n = 0;

    if (!en_raiz) {
        dests[n] = "..";
        etiquetas[n] = "..  (Carpeta superior)";
        n++;
        dests[n] = "/";
        etiquetas[n] = "/   (Carpeta raíz principal)";
        n++;
    }
    for (int i = 0; i < cnt && n < 34; i++) {
        if (items[i].tipo == NODO_DIR) {
            /* No ofrecer la misma carpeta que se esta moviendo */
            int mismo = 1;
            for (int k = 0; origen[k] || items[i].nombre[k]; k++) {
                if (origen[k] != items[i].nombre[k]) { mismo = 0; break; }
            }
            if (mismo) continue;
            int li = n < 32 ? n : 31;
            int p = 0;
            const char *pre = "[CARPETA] ";
            for (int k = 0; pre[k]; k++) lbl_sub[li][p++] = pre[k];
            for (int k = 0; items[i].nombre[k] && p < 40; k++) lbl_sub[li][p++] = items[i].nombre[k];
            lbl_sub[li][p] = '\0';
            dests[n] = items[i].nombre;
            etiquetas[n] = lbl_sub[li];
            n++;
        }
    }

    if (n == 0) return -1; /* no hay carpetas destino disponibles */

    int sel = 0, scr = 0;
    const int x0 = 13, y0 = 6, ancho = 54, alto = 13;

    while (1) {
        if (sel < scr) scr = sel;
        if (sel >= scr + 7) scr = sel - 6;

        kvga_dibujar_caja(x0, y0, ancho, alto, kcol_caja(), kcol_borde());
        kvga_texto_en(x0 + 3, y0 + 1, kcol_caja_tit(), "Mover a qué carpeta:");
        kvga_texto_en(x0 + 25, y0 + 1, kcol_caja(), origen);

        for (int r = 0; r < 7 && (scr + r) < n; r++) {
            int idx = scr + r;
            int y = y0 + 3 + r;
            uint8_t col = (idx == sel) ? kcol_sel() : kcol_caja();
            char bg[51];
            for (int c = 0; c < 50; c++) bg[c] = ' ';
            bg[50] = '\0';
            kvga_texto_en(x0 + 2, y, col, bg);
            kvga_texto_en(x0 + 3, y, col, idx == sel ? "> " : "  ");
            kvga_texto_en(x0 + 5, y, col, etiquetas[idx]);
        }

        kvga_texto_en(x0 + 4, y0 + 11, kcol_caja_ten(), "Arr/Abj: elegir | Enter: mover | ESC: cancelar");
        kset_cursor(x0 + 3, y0 + 3 + (sel - scr));

        int k = teclado_getkey();
        if (k == KEY_ESC) return 0;
        else if (k == KEY_UP) sel = (sel + n - 1) % n;
        else if (k == KEY_DOWN) sel = (sel + 1) % n;
        else if (k == KEY_ENTER) {
            u_scpy(dest_out, dests[sel], max_out);
            return 1;
        }
    }
}

/* ---------- Buscador Visual Interactivo (B) ----------
 * Devuelve 1 si el usuario eligió una carpeta (queda como carpeta actual). */
static int ui_buscar_archivos(void) {
    char patron[48] = "";
    if (!popup_entrada("Buscar en mis Archivos y Carpetas", "Nombre o texto a buscar: ", patron, 44) || !patron[0]) {
        return 0;
    }

    int total = fs_buscar_resultados(patron, find_hits, MAX_HITS_UI);
    int sel = 0, scroll = 0;

    while (1) {
        kvga_barra_titulo("ARGOS - RESULTADOS DE BÚSQUEDA");
        kvga_limpiar_area(1, 23, kcol_fondo());

        kvga_texto_en(2, 2, kcol_acento(), "Búsqueda: ");
        kvga_texto_en(12, 2, kcol_dato(), patron);

        char nstr[12];
        u_uint_str((uint32_t)total, nstr);
        kvga_texto_en(52, 2, kcol_tenue(), "Encontrados: ");
        kvga_texto_en(65, 2, total > 0 ? kcol_ok() : kcol_aviso(), nstr);

        kvga_dibujar_caja(2, 4, 76, 18, kcol_fondo(), kcol_acento());
        kvga_texto_en(4, 5, kcol_acento(), "COINCIDENCIA   TIPO        RUTA COMPLETA");

        if (total == 0) {
            kvga_texto_en(20, 11, kcol_tenue(), "No se encontraron archivos ni carpetas.");
            kvga_texto_en(18, 13, kcol_fondo(), "Pulsa N para otra búsqueda o ESC para volver.");
        } else {
            if (sel < scroll) scroll = sel;
            if (sel >= scroll + 14) scroll = sel - 13;

            for (int r = 0; r < 14 && (scroll + r) < total; r++) {
                int idx = scroll + r;
                int y = 6 + r;
                int is_sel = (idx == sel);
                uint8_t col = is_sel ? kcol_sel() : kcol_fondo();

                char bg[75];
                for (int c = 0; c < 74; c++) bg[c] = ' ';
                bg[74] = '\0';
                kvga_texto_en(3, y, col, bg);

                kvga_texto_en(4, y, is_sel ? col : (find_hits[idx].por_contenido ? kcol_aviso() : kcol_ok()),
                              find_hits[idx].por_contenido ? "[CONTENIDO]" : "[NOMBRE]   ");
                kvga_texto_en(19, y, is_sel ? col : kcol_acento(),
                              find_hits[idx].tipo == NODO_DIR ? "[CARPETA]" : "[ARCHIVO]");
                kvga_texto_en(31, y, is_sel ? col : kcol_dato(), find_hits[idx].ruta);
            }
        }

        barra_inferior(total > 0 ? "Arr/Abj: Elegir | Enter: Ir y abrir | N: Nueva búsqueda | ESC: Volver"
                                 : "N: Nueva búsqueda | ESC: Volver al explorador", 0);
        kset_cursor(3, total > 0 ? (6 + (sel - scroll)) : 11);

        int k = teclado_getkey();
        if (k == KEY_ESC || k == 'q' || k == 'Q') break;
        else if (k == KEY_UP && total > 0) sel = (sel + total - 1) % total;
        else if (k == KEY_DOWN && total > 0) sel = (sel + 1) % total;
        else if (k == 'n' || k == 'N') {
            patron[0] = '\0';
            if (popup_entrada("Nueva búsqueda", "Texto a buscar: ", patron, 44) && patron[0]) {
                total = fs_buscar_resultados(patron, find_hits, MAX_HITS_UI);
                sel = 0; scroll = 0;
            }
        } else if (k == KEY_ENTER && total > 0) {
            fs_find_hit_t *h = &find_hits[sel];
            if (h->tipo == NODO_DIR) {
                fs_ir_a_dir(h->id);
                return 1;
            } else {
                if (fs_ir_a_dir(h->padre) == 0) {
                    if (fs_get_rol() == ROL_INVITADO) visor_archivo_lectura(h->nombre);
                    else fs_edit(h->nombre);
                }
                break;
            }
        }
    }
    return 0;
}

/* Mejora 11: el buscador a la vista en el menú principal (antes solo se
 * llegaba con la tecla B dentro de Mis Archivos). Busca desde la raíz por
 * nombre y por texto dentro de los archivos. Si se elige una carpeta, se
 * abre en Mis Archivos. */
void ui_buscador(void) {
    int16_t antes = fs_dir_actual_id();
    fs_ir_a_dir(-1);
    if (ui_buscar_archivos() == 1) ui_explorador_archivos();
    else fs_ir_a_dir(antes);
}

/* ---------- Mejora 10: Papelera de reciclaje ----------
 * Muestra lo que se borró, de qué carpeta vino, y permite devolverlo
 * (R o Enter), borrarlo para siempre (D) o vaciar todo (V). */
static fs_papelera_item_t pap_items[MAX_HITS_UI];

void ui_papelera(void) {
    int sel = 0, scroll = 0;
    char aviso[80] = "";
    while (1) {
        int total = fs_papelera_listar(pap_items, MAX_HITS_UI);
        if (sel >= total) sel = total > 0 ? total - 1 : 0;
        if (sel < scroll) scroll = sel;
        if (sel >= scroll + 12) scroll = sel - 11;

        kvga_barra_titulo("ARGOS - PAPELERA DE RECICLAJE");
        kvga_limpiar_area(1, 23, kcol_fondo());
        kvga_texto_en(2, 2, kcol_titulo(), "Lo que borras llega aquí. Puedes devolverlo a su carpeta.");
        char n_s[12], o_s[12];
        u_uint_str((uint32_t)total, n_s);
        u_uint_str((uint32_t)fs_papelera_ocupacion(), o_s);
        kvga_texto_en(2, 3, kcol_tenue(), "En la papelera: ");
        kvga_texto_en(18, 3, kcol_dato(), n_s);
        kvga_texto_en(18 + u_slen(n_s), 3, kcol_tenue(), " elemento(s), ocupan ");
        kvga_texto_en(39 + u_slen(n_s), 3, kcol_dato(), o_s);
        kvga_texto_en(39 + u_slen(n_s) + u_slen(o_s), 3, kcol_tenue(), " de los " MAX_NODOS_TXT " lugares del disco");

        kvga_dibujar_caja(2, 5, 76, 15, kcol_fondo(), kcol_acento());
        kvga_texto_en(4, 6, kcol_acento(), "NOMBRE                       TIPO       VENÍA DE");
        if (total == 0) {
            kvga_texto_en(20, 11, kcol_ok(), "La papelera está vacía. ¡Nada que recuperar!");
            kvga_texto_en(14, 13, kcol_tenue(), "Cuando borres algo en Mis Archivos, aparecerá aquí.");
        }
        for (int r = 0; r < 12 && scroll + r < total; r++) {
            int idx = scroll + r, y = 7 + r;
            fs_papelera_item_t *it = &pap_items[idx];
            uint8_t col = (idx == sel) ? kcol_sel() : kcol_fondo();
            char bg[75];
            for (int c = 0; c < 74; c++) bg[c] = ' ';
            bg[74] = '\0';
            kvga_texto_en(3, y, col, bg);
            kvga_texto_en(4, y, idx == sel ? col : kcol_dato(), it->original);
            char tipo[20];
            if (it->tipo == NODO_DIR) {
                u_scpy(tipo, "Carpeta", sizeof(tipo));
                if (it->elementos > 0) {
                    char e[12];
                    u_uint_str((uint32_t)it->elementos, e);
                    u_scpy(tipo, "Carp. (", sizeof(tipo));
                    int p = u_slen(tipo);
                    for (int k = 0; e[k] && p < 17; k++) tipo[p++] = e[k];
                    tipo[p++] = ')';
                    tipo[p] = '\0';
                }
            } else {
                u_scpy(tipo, "Archivo", sizeof(tipo));
            }
            kvga_texto_en(33, y, idx == sel ? col : kcol_acento(), tipo);
            kvga_texto_en(44, y, idx == sel ? col : kcol_tenue(), it->carpeta);
        }

        if (total > 0) {
            fs_papelera_item_t *it = &pap_items[sel];
            kvga_texto_en(2, 21, kcol_acento(), "Se devolverá a: ");
            char dest[110];
            u_scpy(dest, it->carpeta, sizeof(dest));
            int p = u_slen(dest);
            if (p > 1 && p < 100) dest[p++] = '/';
            for (int k = 0; it->original[k] && p < 108; k++) dest[p++] = it->original[k];
            dest[p] = '\0';
            kvga_texto_en(18, 21, kcol_dato(), dest);
        }

        if (aviso[0]) { barra_inferior(aviso, 1); aviso[0] = '\0'; }
        else barra_inferior(total ? "Enter o R: Recuperar | D: Borrar para siempre | V: Vaciar todo | ESC: Volver"
                                  : "ESC: Volver", 0);
        kset_cursor(3, total ? 7 + (sel - scroll) : 24);

        int k = teclado_getkey();
        if (k == KEY_ESC || k == 'q' || k == 'Q') break;
        else if (k == KEY_UP && total) sel = (sel + total - 1) % total;
        else if (k == KEY_DOWN && total) sel = (sel + 1) % total;
        else if ((k == KEY_ENTER || k == 'r' || k == 'R') && total) {
            char dest[80];
            const char *err = 0;
            if (fs_papelera_restaurar(pap_items[sel].nombre, dest, sizeof(dest), &err) == 0) {
                u_scpy(aviso, "Recuperado en ", sizeof(aviso));
                int p = u_slen(aviso);
                for (int i = 0; dest[i] && p < 70; i++) aviso[p++] = dest[i];
                aviso[p] = '\0';
                if (err) u_scpy(aviso, err, sizeof(aviso));
            } else {
                u_scpy(aviso, err ? err : "No se pudo recuperar.", sizeof(aviso));
            }
        } else if ((k == 'd' || k == 'D' || k == KEY_DEL) && total) {
            if (fs_get_rol() != ROL_ADMIN) {
                u_scpy(aviso, "Solo el Administrador puede borrar para siempre.", sizeof(aviso));
            } else if (popup_confirmar("¿Borrar PARA SIEMPRE? No se podrá recuperar.", pap_items[sel].original)) {
                const char *err = 0;
                if (fs_papelera_borrar(pap_items[sel].nombre, &err) == 0)
                    u_scpy(aviso, "Borrado para siempre. Pulsa Guardar en el menú para llevarlo al disco.", sizeof(aviso));
                else u_scpy(aviso, err ? err : "No se pudo borrar.", sizeof(aviso));
            }
        } else if ((k == 'v' || k == 'V') && total) {
            if (fs_get_rol() != ROL_ADMIN) {
                u_scpy(aviso, "Solo el Administrador puede vaciar la papelera.", sizeof(aviso));
            } else if (popup_confirmar("¿Vaciar la papelera? Todo se borrará para siempre.", "")) {
                const char *err = 0;
                int n = fs_papelera_vaciar(&err);
                if (n >= 0) {
                    char ns[12];
                    u_uint_str((uint32_t)n, ns);
                    u_scpy(aviso, "Papelera vaciada: se liberaron ", sizeof(aviso));
                    int p = u_slen(aviso);
                    for (int i = 0; ns[i]; i++) aviso[p++] = ns[i];
                    aviso[p] = '\0';
                    int q = u_slen(aviso);
                    const char *fin = " lugares del disco.";
                    for (int i = 0; fin[i] && q < 78; i++) aviso[q++] = fin[i];
                    aviso[q] = '\0';
                } else u_scpy(aviso, err ? err : "No se pudo vaciar.", sizeof(aviso));
            }
        }
    }
}

/* ---------- Explorador Visual de Archivos y Carpetas ---------- */
void ui_explorador_archivos(void) {
    int sel = 0;
    int scroll = 0;
    char aviso[76];
    aviso[0] = '\0';

    while (1) {
        int en_raiz = fs_en_raiz();
        int cnt = fs_listar_dir_actual(exp_items, MAX_NODOS);
        if (cnt < 0) cnt = 0;
        int total = cnt + (en_raiz ? 0 : 1);
        if (total == 0) sel = 0;
        else if (sel >= total) sel = total - 1;

        if (sel < scroll) scroll = sel;
        if (sel >= scroll + 13) scroll = sel - 12;

        kvga_barra_titulo("ARGOS - MIS ARCHIVOS Y CARPETAS");
        kvga_limpiar_area(1, 23, kcol_fondo());

        char ruta[64];
        fs_ruta_actual_str(ruta, sizeof(ruta));
        int usados = 0, archs = 0, dirs = 0;
        uint32_t bytes_fs = 0;
        fs_contar_nodos(&usados, &archs, &dirs, &bytes_fs);

        kvga_texto_en(2, 2, kcol_acento(), "Carpeta actual: ");
        kvga_texto_en(18, 2, kcol_dato(), ruta);

        char nstr[16];
        u_uint_str((uint32_t)usados, nstr);
        kvga_texto_en(51, 2, kcol_tenue(), "Espacio: ");
        kvga_texto_en(60, 2, kcol_ok(), nstr);
        kvga_texto_en(60 + u_slen(nstr), 2, kcol_tenue(), "/" MAX_NODOS_TXT " (32KB)");

        if (fs_hay_cambios()) {
            kvga_texto_en(2, 3, kcol_aviso(), "Aviso: tienes cambios sin guardar (pulsa G para guardar en el disco).");
        } else {
            kvga_texto_en(2, 3, kcol_ok(), "Estado: todos tus archivos están guardados en el disco.");
        }

        kvga_dibujar_caja(2, 4, 76, 17, kcol_fondo(), kcol_acento());
        kvga_texto_en(4, 5, kcol_acento(), "TIPO        NOMBRE                            DETALLE");

        if (total == 0) {
            kvga_texto_en(22, 11, kcol_tenue(), "(Esta carpeta está vacía)");
            kvga_texto_en(13, 13, kcol_fondo(), "Pulsa N para crear un archivo o C para crear una carpeta.");
        } else {
            for (int row = 0; row < 13 && (scroll + row) < total; row++) {
                int idx = scroll + row;
                int y = 6 + row;
                int is_sel = (idx == sel);
                uint8_t col_base = is_sel ? kcol_sel() : kcol_fondo();

                char bg[75];
                for (int c = 0; c < 74; c++) bg[c] = ' ';
                bg[74] = '\0';
                kvga_texto_en(3, y, col_base, bg);

                if (!en_raiz && idx == 0) {
                    kvga_texto_en(4, y, is_sel ? kcol_sel() : kcol_aviso(), "[SUBIR]     ..  (Volver a carpeta anterior)");
                } else {
                    int fi = en_raiz ? idx : (idx - 1);
                    fs_item_t *it = &exp_items[fi];
                    if (it->tipo == NODO_DIR) {
                        kvga_texto_en(4, y, is_sel ? kcol_sel() : kcol_acento(), "[CARPETA]");
                        kvga_texto_en(16, y, is_sel ? kcol_sel() : kcol_dato(), it->nombre);
                        kvga_texto_en(50, y, is_sel ? kcol_sel() : kcol_tenue(), "Enter para abrir");
                    } else {
                        kvga_texto_en(4, y, is_sel ? kcol_sel() : kcol_ok(), "[ARCHIVO]");
                        kvga_texto_en(16, y, is_sel ? kcol_sel() : kcol_fondo(), it->nombre);
                        char tbuf[16];
                        u_uint_str(it->tam, tbuf);
                        kvga_texto_en(50, y, is_sel ? kcol_sel() : kcol_tenue(), tbuf);
                        kvga_texto_en(50 + u_slen(tbuf), y, is_sel ? kcol_sel() : kcol_tenue(), " B");
                        if (fs_get_rol() == ROL_INVITADO || !(it->permisos & PERM_W)) {
                            kvga_texto_en(62, y, is_sel ? kcol_sel() : kcol_aviso(), "(Solo lect.)");
                        }
                    }
                }
            }
        }

        /* Leyenda clara de dos filas encima de la barra de estado */
        if (fs_get_rol() == ROL_INVITADO) {
            kvga_texto_en(3, 22, kcol_acento(), "Enter: Abrir / Leer  |  X: Ejecutar .arg  |  B: Buscar  |  ESC: Menú");
            kvga_texto_en(3, 23, kcol_tenue(),  "Modo Invitado: solo lectura (no puedes crear, mover ni borrar).");
        } else {
            kvga_texto_en(3, 22, kcol_acento(), "Enter: Abrir | N: Arch | C: Carp | X: Script .arg | B: Buscar | G: Guardar");
            kvga_texto_en(3, 23, kcol_tenue(),
                fs_get_rol() == ROL_ADMIN
                    ? "R: Renombrar  |  P: Copiar   |  M: Mover    |  D: Borrar  |  ESC: Menú"
                    : "R: Renombrar  |  P: Copiar   |  M: Mover    |  ESC: Volver al Menú");
        }

        if (aviso[0]) {
            barra_inferior(aviso, 1);
            aviso[0] = '\0';
        } else {
            barra_inferior("Flechas Arr/Abj: Elegir | Retroceso: Subir carpeta | ESC: Menú Principal", 0);
        }
        kset_cursor(3, total > 0 ? (6 + (sel - scroll)) : 11);

        int k = teclado_getkey();
        if (k == KEY_ESC || k == 'q' || k == 'Q') {
            break;
        } else if (k == KEY_UP && total > 0) {
            sel = (sel + total - 1) % total;
        } else if (k == KEY_DOWN && total > 0) {
            sel = (sel + 1) % total;
        } else if (k == KEY_BS && !en_raiz) {
            fs_cd("..");
            sel = 0; scroll = 0;
        } else if (k == KEY_ENTER && total > 0) {
            if (!en_raiz && sel == 0) {
                fs_cd("..");
                sel = 0; scroll = 0;
            } else {
                int fi = en_raiz ? sel : (sel - 1);
                fs_item_t *it = &exp_items[fi];
                if (it->tipo == NODO_DIR && en_raiz && it->id >= 0 && fs_es_papelera_o_dentro(it->id) &&
                    u_igual(it->nombre, "Papelera")) {
                    ui_papelera();               /* Mejora 10: la papelera tiene su pantalla */
                } else if (it->tipo == NODO_DIR) {
                    if (fs_cd(it->nombre) == 0) {
                        sel = 0; scroll = 0;
                    } else {
                        u_scpy(aviso, "No tienes permiso de acceso a esa carpeta.", sizeof(aviso));
                    }
                } else {
                    if (fs_get_rol() == ROL_INVITADO || !(it->permisos & PERM_W)) {
                        if (it->permisos & PERM_R) visor_archivo_lectura(it->nombre);
                        else u_scpy(aviso, "Este archivo no tiene permiso de lectura.", sizeof(aviso));
                    } else {
                        fs_edit(it->nombre);
                    }
                }
            }
        } else if (k == 'n' || k == 'N') {
            if (fs_get_rol() == ROL_INVITADO) {
                u_scpy(aviso, "Modo Invitado: solo puedes leer archivos.", sizeof(aviso));
            } else {
                char nom[33] = "";
                if (popup_entrada("Crear nuevo archivo", "Nombre (ej. nota.txt): ", nom, 32) && nom[0]) {
                    ui_editar_archivo_nuevo(nom, aviso, sizeof(aviso));
                }
            }
        } else if (k == 'c' || k == 'C' || k == 'k' || k == 'K') {
            char nom[33] = "";
            if (popup_entrada("Crear nueva carpeta", "Nombre de la carpeta: ", nom, 32) && nom[0]) {
                const char *err = 0;
                if (fs_mkdir_silencioso(nom, &err) >= 0) {
                    u_scpy(aviso, "Carpeta creada. Recuerda pulsar G para guardar en disco.", sizeof(aviso));
                } else {
                    u_scpy(aviso, err ? err : "No se pudo crear la carpeta.", sizeof(aviso));
                }
            }
        } else if (k == 'b' || k == 'B') {
            ui_buscar_archivos();
            sel = 0; scroll = 0;
        } else if (k == 'r' || k == 'R') {
            if (total == 0 || (!en_raiz && sel == 0)) continue;
            if (fs_get_rol() == ROL_INVITADO) {
                u_scpy(aviso, "Modo Invitado: no puedes renombrar elementos.", sizeof(aviso));
                continue;
            }
            int fi = en_raiz ? sel : (sel - 1);
            fs_item_t *it = &exp_items[fi];
            char nuevo[33];
            u_scpy(nuevo, it->nombre, sizeof(nuevo));
            if (popup_entrada("Renombrar elemento", "Nuevo nombre: ", nuevo, 32) && nuevo[0]) {
                const char *err = 0;
                if (fs_renombrar_silencioso(it->nombre, nuevo, &err) == 0) {
                    u_scpy(aviso, "Renombrado correctamente. Pulsa G para guardar en disco.", sizeof(aviso));
                } else {
                    u_scpy(aviso, err ? err : "No se pudo renombrar.", sizeof(aviso));
                }
            }
        } else if (k == 'p' || k == 'P') {
            if (total == 0 || (!en_raiz && sel == 0)) continue;
            if (fs_get_rol() == ROL_INVITADO) {
                u_scpy(aviso, "Modo Invitado: no puedes copiar archivos.", sizeof(aviso));
                continue;
            }
            int fi = en_raiz ? sel : (sel - 1);
            fs_item_t *it = &exp_items[fi];
            if (it->tipo != NODO_ARCH) {
                u_scpy(aviso, "Solo se pueden copiar archivos (selecciona un archivo).", sizeof(aviso));
                continue;
            }
            char dest[33];
            int dp = 0;
            const char *pre = "copia_";
            for (int i = 0; pre[i] && dp < 31; i++) dest[dp++] = pre[i];
            for (int i = 0; it->nombre[i] && dp < 31; i++) dest[dp++] = it->nombre[i];
            dest[dp] = '\0';
            if (popup_entrada("Copiar archivo (nombre o carpeta)", "Destino: ", dest, 32) && dest[0]) {
                const char *err = 0;
                if (fs_copiar_silencioso(it->nombre, dest, &err) == 0) {
                    u_scpy(aviso, "Archivo copiado. Pulsa G para guardar en disco.", sizeof(aviso));
                } else {
                    u_scpy(aviso, err ? err : "No se pudo copiar.", sizeof(aviso));
                }
            }
        } else if (k == 'm' || k == 'M') {
            if (total == 0 || (!en_raiz && sel == 0)) continue;
            if (fs_get_rol() == ROL_INVITADO) {
                u_scpy(aviso, "Modo Invitado: no puedes mover elementos.", sizeof(aviso));
                continue;
            }
            int fi = en_raiz ? sel : (sel - 1);
            fs_item_t *it = &exp_items[fi];
            char dest[33] = "";
            int r = popup_elegir_destino_mover(it->nombre, en_raiz, exp_items, cnt, dest, sizeof(dest));
            if (r == -1) {
                u_scpy(aviso, "Crea primero una carpeta (pulsa C) para poder mover elementos.", sizeof(aviso));
            } else if (r == 1 && dest[0]) {
                const char *err = 0;
                if (fs_mover_silencioso(it->nombre, dest, &err) == 0) {
                    u_scpy(aviso, "Elemento movido correctamente. Pulsa G para guardar.", sizeof(aviso));
                } else {
                    u_scpy(aviso, err ? err : "No se pudo mover.", sizeof(aviso));
                }
            }
        } else if (k == 'd' || k == 'D' || k == KEY_DEL) {
            if (total == 0 || (!en_raiz && sel == 0)) continue;
            int fi = en_raiz ? sel : (sel - 1);
            fs_item_t *it = &exp_items[fi];
            /* Mejora 10: borrar envía a la Papelera; dentro de ella, borra
             * para siempre. Por eso la pregunta cambia según dónde estás. */
            int en_pap = fs_es_papelera_o_dentro(it->id);
            if (en_pap && en_raiz && it->tipo == NODO_DIR && u_igual(it->nombre, "Papelera")) {
                u_scpy(aviso, "La Papelera no se borra. Ábrela con Enter y pulsa V para vaciarla.", sizeof(aviso));
            } else if (fs_get_rol() != ROL_ADMIN) {
                const char *err = 0;
                fs_eliminar_silencioso(it->nombre, &err);
                u_scpy(aviso, err ? err : "Sin permiso para eliminar.", sizeof(aviso));
            } else if (popup_confirmar(en_pap ? "¿Borrar PARA SIEMPRE? No se podrá recuperar."
                                              : "¿Enviar a la Papelera? (se puede recuperar)", it->nombre)) {
                const char *err = 0;
                int r = fs_eliminar_silencioso(it->nombre, &err);
                if (r == 1) {
                    u_scpy(aviso, "Enviado a la Papelera. Si te equivocaste, recupéralo desde allí.", sizeof(aviso));
                } else if (r == 2) {
                    u_scpy(aviso, "Borrado para siempre. Pulsa G para guardar en disco.", sizeof(aviso));
                } else {
                    u_scpy(aviso, err ? err : "No se pudo eliminar.", sizeof(aviso));
                }
            }
        } else if (k == 'x' || k == 'X') {
            if (total == 0 || (!en_raiz && sel == 0)) continue;
            int fi = en_raiz ? sel : (sel - 1);
            fs_item_t *it = &exp_items[fi];
            if (it->tipo != NODO_ARCH) {
                u_scpy(aviso, "Selecciona un archivo de script (.arg o .txt) para ejecutar.", sizeof(aviso));
            } else {
                kernel_ejecutar_script_ui(it->nombre);
            }
        } else if (k == 'g' || k == 'G') {
            const char *err = 0;
            if (fs_save_silencioso(&err) == 0) {
                u_scpy(aviso, "¡Listo! Todos tus archivos y ajustes fueron guardados en el disco.", sizeof(aviso));
            } else {
                u_scpy(aviso, err ? err : "No se pudo guardar en el disco.", sizeof(aviso));
            }
        }
    }
}

/* ---------- Panel de Ajustes Sencillos (con persistencia en disco) ---------- */
static void ui_ajustes(void) {
    int sel = 0;
    char aviso[76];
    aviso[0] = '\0';

    while (1) {
        kvga_barra_titulo("ARGOS - AJUSTES DEL SISTEMA");
        kvga_limpiar_area(1, 23, kcol_fondo());

        kvga_dibujar_caja(7, 2, 66, 18, kcol_caja(), kcol_borde());
        kvga_texto_en(21, 3, kcol_caja_tit(), "AJUSTES RÁPIDOS DE ARGOS OS");

        char ip_txt[20];
        if (net_tiene_ip()) u_ip_str(net_mi_ip(), ip_txt);
        else u_scpy(ip_txt, "Sin IP", sizeof(ip_txt));

        int tz = reloj_get_tz();
        char tz_txt[16];
        int p = 0;
        if (tz == 0) u_scpy(tz_txt, "Sistema (0h)", sizeof(tz_txt));
        else {
            tz_txt[p++] = (tz > 0) ? '+' : '-';
            char nt[6];
            u_uint_str((uint32_t)(tz > 0 ? tz : -tz), nt);
            for (int i = 0; nt[i]; i++) tz_txt[p++] = nt[i];
            tz_txt[p++] = ' '; tz_txt[p++] = 'h'; tz_txt[p] = '\0';
        }

        const char *items[7] = {
            "1. Cambiar idioma de teclado  ->",
            "2. Ajustar hora local (UTC)   ->",
            "3. Cambiar tema visual        ->",
            "4. Reconectar Internet (DHCP) ->",
            "5. Ver información del equipo ->",
            "6. Volver al Menú Principal",
            "7. Ver el tutorial de bienvenida"
        };
        const char *vals[7] = {
            teclado_layout_nombre(),
            tz_txt,
            kernel_tema_nombre(),
            ip_txt,
            "RAM, CPU, Disco y Red",
            "",
            ""
        };

        for (int i = 0; i < 7; i++) {
            int y = 5 + i * 2;
            uint8_t col = (i == sel) ? kcol_sel() : kcol_caja();
            char bg[63];
            for (int c = 0; c < 62; c++) bg[c] = ' ';
            bg[62] = '\0';
            kvga_texto_en(9, y, col, bg);
            kvga_texto_en(10, y, col, i == sel ? "> " : "  ");
            kvga_texto_en(12, y, col, items[i]);
            if (vals[i][0]) kvga_texto_en(45, y, i == sel ? kcol_sel() : kcol_borde(), vals[i]);
        }

        kvga_texto_en(9, 21, kcol_tenue(),
            "Teclado, hora y tema se guardan solos para los próximos reinicios.");

        if (aviso[0]) {
            barra_inferior(aviso, 1);
            aviso[0] = '\0';
        } else {
            barra_inferior("Arr/Abj o 1-7: Elegir | Enter: Cambiar ajuste | ESC: Volver al Menú", 0);
        }
        kset_cursor(10, 5 + sel * 2);

        int k = teclado_getkey();
        if (k == KEY_ESC) break;
        else if (k == KEY_UP) sel = (sel + 6) % 7;
        else if (k == KEY_DOWN) sel = (sel + 1) % 7;
        else if (k >= '1' && k <= '7') { sel = k - '1'; k = KEY_ENTER; }

        if (k == KEY_ENTER) {
            if (sel == 6) {
                tutorial_mostrar(kernel_usuario_nombre_completo());   /* Mejora 13 */
            } else if (sel == 0) {
                int nl = (teclado_get_layout() + 1) % 3;
                teclado_set_layout(nl);
                kernel_guardar_prefs();
                u_scpy(aviso, "Teclado cambiado y guardado en preferencias.", sizeof(aviso));
            } else if (sel == 1) {
                int ntz = (tz == 0) ? -5 : (tz == -5 ? -3 : (tz == -3 ? 1 : 0));
                reloj_set_tz(ntz);
                kernel_guardar_prefs();
                u_scpy(aviso, "Hora local actualizada y guardada en preferencias.", sizeof(aviso));
            } else if (sel == 2) {
                int nt = (kernel_get_tema() + 1) % 3;
                kernel_set_tema(nt);
                kernel_guardar_prefs();
                u_scpy(aviso, "Tema visual aplicado y guardado en preferencias.", sizeof(aviso));
            } else if (sel == 3) {
                barra_inferior("Conectando a la red por DHCP y probando servidor académico...", 1);
                if (net_dhcp(1) == 0) {
                    scholar_init();
                    if (scholar_probar_salud() == 0)
                        u_scpy(aviso, "¡Conectado! Internet y Google Académico en línea.", sizeof(aviso));
                    else
                        u_scpy(aviso, "IP obtenida, pero la pasarela no responde. Usa Internet -> 6.", sizeof(aviso));
                } else {
                    u_scpy(aviso, "No se pudo obtener IP. Revisa VirtualBox -> Red -> NAT.", sizeof(aviso));
                }
            } else if (sel == 4) {
                kernel_mostrar_sysinfo();
                kvga_texto_en(2, 22, kcol_aviso(), "Pulsa cualquier tecla para volver a Ajustes...");
                teclado_getkey();
            } else if (sel == 5) {
                break;
            }
        }
    }
}

/* ---------- Submenu de Salir / Apagar ---------- */
static int ui_menu_salir(void) {
    int sel = 0;
    const int x0 = 16, y0 = 7, ancho = 48, alto = 11;
    const char *ops[4] = {
        "1. Cambiar / Crear usuario (Cerrar sesión)",
        "2. Reiniciar computadora",
        "3. Suspender / Apagar equipo",
        "4. Cancelar y volver al menú"
    };

    while (1) {
        kvga_dibujar_caja(x0, y0, ancho, alto, kcol_caja(), kcol_borde());
        kvga_texto_en(x0 + 11, y0 + 1, kcol_caja_tit(), "OPCIONES DE SESIÓN Y ENERGÍA");
        for (int i = 0; i < 4; i++) {
            int y = y0 + 3 + i;
            uint8_t col = (i == sel) ? kcol_sel() : kcol_caja();
            char bg[45];
            for (int c = 0; c < 44; c++) bg[c] = ' ';
            bg[44] = '\0';
            kvga_texto_en(x0 + 2, y, col, bg);
            kvga_texto_en(x0 + 3, y, col, i == sel ? "> " : "  ");
            kvga_texto_en(x0 + 5, y, col, ops[i]);
        }
        kvga_texto_en(x0 + 6, y0 + 9, kcol_caja_ten(), "Arr/Abj: elegir | Enter: aceptar");
        kset_cursor(x0 + 3, y0 + 3 + sel);

        int k = teclado_getkey();
        if (k == KEY_ESC) return -1;
        else if (k == KEY_UP) sel = (sel + 3) % 4;
        else if (k == KEY_DOWN) sel = (sel + 1) % 4;
        else if (k >= '1' && k <= '4') { sel = k - '1'; k = KEY_ENTER; }

        if (k == KEY_ENTER) {
            if (sel == 0) return 1; /* logout */
            if (sel == 1) return 2; /* reboot */
            if (sel == 2) return 3; /* shutdown */
            return -1;
        }
    }
}

extern int net_http_get_ex(const char *host, uint16_t port, const char *ruta,
                           char *out_buf, int max_len, int *http_code, int cancel_esc);

static char edu_rx_buf[4096];

static int edu_slen(const char *s) {
    int n = 0;
    while (s[n]) n++;
    return n;
}

static void edu_url_encode(const char *src, char *dst, int max_len) {
    static const char hx[] = "0123456789ABCDEF";
    int j = 0;
    for (int i = 0; src[i] && j + 4 < max_len; i++) {
        uint8_t c = (uint8_t)src[i];
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
            (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.') {
            dst[j++] = (char)c;
        } else if (c == ' ') {
            dst[j++] = '%'; dst[j++] = '2'; dst[j++] = '0';
        } else {
            uint8_t u1 = 0, u2 = 0;
            if      (c == 0xA0 || c == 0xE1) { u1 = 0xC3; u2 = 0xA1; }
            else if (c == 0x82 || c == 0xE9) { u1 = 0xC3; u2 = 0xA9; }
            else if (c == 0xA1 || c == 0xED) { u1 = 0xC3; u2 = 0xAD; }
            else if (c == 0xA2 || c == 0xF3) { u1 = 0xC3; u2 = 0xB3; }
            else if (c == 0xA3 || c == 0xFA) { u1 = 0xC3; u2 = 0xBA; }
            else if (c == 0xA4 || c == 0xF1) { u1 = 0xC3; u2 = 0xB1; }
            else if (c == 0xA5 || c == 0xD1) { u1 = 0xC3; u2 = 0x91; }
            else if (c == 0x81 || c == 0xFC) { u1 = 0xC3; u2 = 0xBC; }
            if (u1 && j + 7 < max_len) {
                dst[j++] = '%'; dst[j++] = hx[u1 >> 4]; dst[j++] = hx[u1 & 0xF];
                dst[j++] = '%'; dst[j++] = hx[u2 >> 4]; dst[j++] = hx[u2 & 0xF];
            } else {
                dst[j++] = '%'; dst[j++] = hx[c >> 4]; dst[j++] = hx[c & 0xF];
            }
        }
    }
    dst[j] = '\0';
}

static const char *edu_http_body(const char *raw) {
    for (int i = 0; raw[i]; i++) {
        if (raw[i] == '\r' && raw[i+1] == '\n' && raw[i+2] == '\r' && raw[i+3] == '\n')
            return raw + i + 4;
        if (raw[i] == '\n' && raw[i+1] == '\n')
            return raw + i + 2;
    }
    return raw;
}

static int edu_extraer_campo(const char *body, const char *pref, char *out, int max_out) {
    int plen = edu_slen(pref);
    const char *p = body;
    out[0] = '\0';
    while (*p) {
        int ok = 1;
        for (int i = 0; i < plen; i++) {
            if (p[i] != pref[i]) { ok = 0; break; }
        }
        if (ok) {
            p += plen;
            int j = 0;
            while (*p && *p != '\n' && *p != '\r' && j + 1 < max_out) {
                out[j++] = *p++;
            }
            out[j] = '\0';
            return 1;
        }
        while (*p && *p != '\n') p++;
        if (*p == '\n') p++;
    }
    return 0;
}

static int edu_dibujar_wrap(int x, int y, int w, int max_rows, uint8_t col, const char *txt) {
    int r = 0;
    const char *p = txt;
    while (*p && r < max_rows) {
        while (*p == ' ') p++;
        if (!*p) break;
        int len = 0, vis = 0, last_sp = -1;
        while (p[len]) {
            uint8_t b = (uint8_t)p[len];
            int step = ((b & 0xC0) == 0xC0 && p[len + 1]) ? 2 : 1;
            if (vis + 1 > w) break;
            if (p[len] == ' ') last_sp = len;
            len += step;
            vis++;
        }
        if (p[len] && last_sp > 0) len = last_sp;
        if (len == 0) len = 1;
        char lin[160];
        int cpy = (len < 159) ? len : 159;
        for (int i = 0; i < cpy; i++) lin[i] = p[i];
        lin[cpy] = '\0';
        kvga_texto_en(x, y + r, col, lin);
        p += len;
        r++;
    }
    return r;
}

static int edu_pedir_texto(const char *titulo_bar, const char *caja_tit, const char *etiqueta,
                           const char *sub_info, char *buf, int max_len, int *modo_toggle,
                           const char *lbl_m0, const char *lbl_m1) {
    int len = edu_slen(buf);
    while (1) {
        kvga_barra_titulo(titulo_bar);
        kvga_limpiar_area(1, 23, kcol_fondo());
        kvga_dibujar_caja(6, 5, 68, 13, kcol_caja(), kcol_borde());
        kvga_texto_en(9, 7, kcol_caja_tit(), caja_tit);

        if (modo_toggle) {
            kvga_texto_en(9, 9, kcol_borde(), "Idioma : ");
            kvga_texto_en(18, 9, kcol_sel(), (*modo_toggle == 0) ? lbl_m0 : lbl_m1);
            kvga_texto_en(43, 9, kcol_tenue(), "(Pulsa TAB para cambiar)");
        }

        kvga_texto_en(9, 11, kcol_borde(), etiqueta);
        char campo[54];
        for (int i = 0; i < 52; i++) campo[i] = ' ';
        campo[52] = '\0';
        kvga_texto_en(9, 12, 0x0F, campo);

        int show_off = (len > 50) ? (len - 50) : 0;
        kvga_texto_en(10, 12, 0x0F, buf + show_off);

        kvga_texto_en(9, 15, kcol_tenue(), sub_info);
        barra_inferior("Escribe y pulsa Enter para consultar | TAB: Idioma | ESC: Volver", 0);
        kset_cursor(10 + (len - show_off), 12);

        int k = teclado_getkey();
        if (k == KEY_ESC) return 0;
        if (k == KEY_TAB && modo_toggle) {
            *modo_toggle = !(*modo_toggle);
        } else if (k == KEY_ENTER) {
            if (len > 0) return 1;
        } else if (k == KEY_BS) {
            if (len > 0) {
                len--;
                buf[len] = '\0';
            }
        } else if (k >= 32 && k < 255 && k != 127 && len + 1 < max_len) {
            buf[len++] = (char)k;
            buf[len] = '\0';
        }
    }
}

static void ui_diccionario_escolar(void) {
    int lang_en = 0;
    char palabra[64] = "";

    while (1) {
        if (!edu_pedir_texto(
                "ARGOS - DICCIONARIO ESCOLAR",
                "CONSULTA DE DEFINICIONES",
                "Palabra a buscar:",
                "Ejemplos: algoritmo, fotosíntesis, democracia, computer",
                palabra, sizeof(palabra), &lang_en,
                " Español (ES) ", " Inglés (EN)  ")) {
            return;
        }

        kvga_barra_titulo("ARGOS - DICCIONARIO ESCOLAR");
        kvga_limpiar_area(1, 23, kcol_fondo());
        kvga_dibujar_caja(12, 9, 56, 5, kcol_caja(), kcol_borde());
        kvga_texto_en(16, 11, kcol_caja_tit(), "Buscando definición en línea...");
        barra_inferior("Conectando con el diccionario...", 1);

        if (!net_tiene_ip()) net_dhcp(1);

        char enc[192], ruta[256];
        edu_url_encode(palabra, enc, sizeof(enc));
        int pos = 0;
        const char *p1 = "/dict?q=";
        const char *p2 = lang_en ? "&lang=en" : "&lang=es";
        for (int i = 0; p1[i] && pos + 1 < (int)sizeof(ruta); i++) ruta[pos++] = p1[i];
        for (int i = 0; enc[i] && pos + 1 < (int)sizeof(ruta); i++) ruta[pos++] = enc[i];
        for (int i = 0; p2[i] && pos + 1 < (int)sizeof(ruta); i++) ruta[pos++] = p2[i];
        ruta[pos] = '\0';

        int code = 0;
        int n = net_http_get_ex(scholar_gateway_host(), scholar_gateway_port(),
                                ruta, edu_rx_buf, (int)sizeof(edu_rx_buf), &code, 1);

        char w_out[64] = "", tipo[64] = "", d1[240] = "", d2[240] = "", d3[240] = "", ex1[200] = "";
        int ok = 0;
        if (n > 0 && code == 200) {
            const char *body = edu_http_body(edu_rx_buf);
            edu_extraer_campo(body, "WORD: ", w_out, sizeof(w_out));
            edu_extraer_campo(body, "TYPE: ", tipo, sizeof(tipo));
            edu_extraer_campo(body, "DEF1: ", d1, sizeof(d1));
            edu_extraer_campo(body, "DEF2: ", d2, sizeof(d2));
            edu_extraer_campo(body, "DEF3: ", d3, sizeof(d3));
            edu_extraer_campo(body, "EX1: ",  ex1, sizeof(ex1));
            if (d1[0]) ok = 1;
        }

        char aviso[76] = "";
        while (1) {
            kvga_barra_titulo("ARGOS - DICCIONARIO ESCOLAR");
            kvga_limpiar_area(1, 23, kcol_fondo());
            kvga_dibujar_caja(3, 2, 74, 20, kcol_caja(), kcol_borde());

            if (!ok) {
                kvga_texto_en(6, 6, 0x1E, "No se pudo consultar el diccionario en este momento.");
                kvga_texto_en(6, 8, kcol_caja(), "Verifica tu conexión a Internet o intenta con otra palabra.");
            } else {
                kvga_texto_en(6, 4, kcol_caja_tit(), w_out[0] ? w_out : palabra);
                kvga_texto_en(6, 5, kcol_acento(), tipo[0] ? tipo : "Definición");

                int y = 7;
                kvga_texto_en(6, y, kcol_borde(), "1.");
                y += edu_dibujar_wrap(9, y, 65, 4, kcol_caja(), d1) + 1;

                if (d2[0] && y <= 17) {
                    kvga_texto_en(6, y, kcol_borde(), "2.");
                    y += edu_dibujar_wrap(9, y, 65, 3, kcol_caja(), d2) + 1;
                }
                if (d3[0] && y <= 18) {
                    kvga_texto_en(6, y, kcol_borde(), "3.");
                    y += edu_dibujar_wrap(9, y, 65, 2, kcol_caja(), d3) + 1;
                }
                if (ex1[0] && y <= 19) {
                    kvga_texto_en(6, y, kcol_tenue(), "Ejemplo:");
                    edu_dibujar_wrap(15, y, 59, 2, kcol_tenue(), ex1);
                }
            }

            if (aviso[0]) {
                barra_inferior(aviso, 1);
                aviso[0] = '\0';
            } else {
                barra_inferior("Enter / N: Nueva palabra | C: Copiar definición | ESC: Volver", 0);
            }

            int k = teclado_getkey();
            if (k == KEY_ESC) return;
            if (k == KEY_ENTER || k == 'n' || k == 'N') {
                palabra[0] = '\0';
                break;
            }
            if ((k == 'c' || k == 'C') && ok) {
                clip_copiar(d1, edu_slen(d1));
                u_scpy(aviso, "Definición copiada al portapapeles (Ctrl+V para pegar).", sizeof(aviso));
            }
        }
    }
}

static void ui_traductor_escolar(void) {
    int dir_en_es = 0;
    char texto[120] = "";

    while (1) {
        if (!edu_pedir_texto(
                "ARGOS - TRADUCTOR (ESPAÑOL / INGLÉS)",
                "TRADUCTOR ESCOLAR RÁPIDO",
                "Texto o frase a traducir:",
                "Pulsa TAB para cambiar entre Español->Inglés e Inglés->Español",
                texto, sizeof(texto), &dir_en_es,
                " Español -> Inglés ", " Inglés -> Español ")) {
            return;
        }

        kvga_barra_titulo("ARGOS - TRADUCTOR (ESPAÑOL / INGLÉS)");
        kvga_limpiar_area(1, 23, kcol_fondo());
        kvga_dibujar_caja(12, 9, 56, 5, kcol_caja(), kcol_borde());
        kvga_texto_en(18, 11, kcol_caja_tit(), "Traduciendo texto en línea...");
        barra_inferior("Conectando con el traductor...", 1);

        if (!net_tiene_ip()) net_dhcp(1);

        char enc[360], ruta[420];
        edu_url_encode(texto, enc, sizeof(enc));
        int pos = 0;
        const char *p1 = "/translate?q=";
        const char *p2 = dir_en_es ? "&src=en&dst=es" : "&src=es&dst=en";
        for (int i = 0; p1[i] && pos + 1 < (int)sizeof(ruta); i++) ruta[pos++] = p1[i];
        for (int i = 0; enc[i] && pos + 1 < (int)sizeof(ruta); i++) ruta[pos++] = enc[i];
        for (int i = 0; p2[i] && pos + 1 < (int)sizeof(ruta); i++) ruta[pos++] = p2[i];
        ruta[pos] = '\0';

        int code = 0;
        int n = net_http_get_ex(scholar_gateway_host(), scholar_gateway_port(),
                                ruta, edu_rx_buf, (int)sizeof(edu_rx_buf), &code, 1);

        char orig[220] = "", trans[256] = "", alt[200] = "";
        int ok = 0;
        if (n > 0 && code == 200) {
            const char *body = edu_http_body(edu_rx_buf);
            edu_extraer_campo(body, "ORIG: ",  orig,  sizeof(orig));
            edu_extraer_campo(body, "TRANS: ", trans, sizeof(trans));
            edu_extraer_campo(body, "ALT: ",   alt,   sizeof(alt));
            if (trans[0]) ok = 1;
        }

        char aviso[76] = "";
        while (1) {
            kvga_barra_titulo("ARGOS - TRADUCTOR (ESPAÑOL / INGLÉS)");
            kvga_limpiar_area(1, 23, kcol_fondo());
            kvga_dibujar_caja(3, 3, 74, 18, kcol_caja(), kcol_borde());

            kvga_texto_en(6, 5, kcol_sel(),
                          dir_en_es ? " Inglés -> Español " : " Español -> Inglés ");

            if (!ok) {
                kvga_texto_en(6, 8, 0x1E, "No se pudo traducir en este momento.");
                kvga_texto_en(6, 10, kcol_caja(), "Verifica tu conexión a Internet e intenta nuevamente.");
            } else {
                kvga_texto_en(6, 8, kcol_borde(), "Original:");
                edu_dibujar_wrap(8, 9, 66, 3, kcol_tenue(), orig[0] ? orig : texto);

                kvga_texto_en(6, 13, kcol_borde(), "Traducción:");
                edu_dibujar_wrap(8, 14, 66, 3, kcol_caja_tit(), trans);

                if (alt[0]) {
                    kvga_texto_en(6, 18, kcol_tenue(), "Alternativa:");
                    edu_dibujar_wrap(19, 18, 55, 2, kcol_tenue(), alt);
                }
            }

            if (aviso[0]) {
                barra_inferior(aviso, 1);
                aviso[0] = '\0';
            } else {
                barra_inferior("Enter / N: Nueva frase | C: Copiar traducción | ESC: Volver", 0);
            }

            int k = teclado_getkey();
            if (k == KEY_ESC) return;
            if (k == KEY_ENTER || k == 'n' || k == 'N') {
                texto[0] = '\0';
                break;
            }
            if ((k == 'c' || k == 'C') && ok) {
                clip_copiar(trans, edu_slen(trans));
                u_scpy(aviso, "Traducción copiada al portapapeles (Ctrl+V para pegar).", sizeof(aviso));
            }
        }
    }
}

/* ---------- Diagnóstico de red paso a paso ----------
 * Revisa la conexión por capas, de abajo hacia arriba, y dice en palabras
 * simples cuál paso falla:
 *   1) Tarjeta de red (Intel e1000 encontrada por PCI)
 *   2) Dirección IP (DHCP)
 *   3) DNS (traducir google.com a una IP)
 *   4) Pasarela de ARGOS (/health), que es la que entra a Google Académico y YouTube
 * Con la tecla C se puede cambiar la pasarela (queda guardada en pasarela.cfg).
 */
static void diag_linea(int y, const char *paso, int estado, const char *detalle) {
    /* estado: 1 = bien, 0 = falla, -1 = no se pudo probar */
    kvga_texto_en(9, y, kcol_caja(), paso);
    if (estado == 1)       kvga_texto_en(36, y, kcol_ok(),    "[ OK ]   ");
    else if (estado == 0)  kvga_texto_en(36, y, kcol_aviso(), "[FALLA]  ");
    else                   kvga_texto_en(36, y, kcol_caja_ten(), "[ -- ]   ");
    kvga_texto_en(45, y, kcol_caja_ten(), detalle);
}

static void ui_diagnostico_red(void) {
    char aviso[76] = "";
    while (1) {
        kvga_barra_titulo("ARGOS - VERIFICAR CONEXIÓN A INTERNET");
        kvga_limpiar_area(1, 23, kcol_fondo());
        kvga_dibujar_caja(6, 2, 68, 20, kcol_caja(), kcol_borde());
        kvga_texto_en(20, 3, kcol_caja_tit(), "DIAGNÓSTICO DE RED PASO A PASO");
        barra_inferior("Probando la conexión, espera unos segundos...", 1);

        /* Paso 1: tarjeta de red */
        int ok_nic = net_listo();
        diag_linea(5, "1. Tarjeta de red", ok_nic, ok_nic ? "Intel PRO/1000" : "no encontrada");

        /* Paso 2: IP por DHCP (si no hay, se intenta de nuevo) */
        int ok_ip = -1;
        char ip_txt[20] = "";
        if (ok_nic) {
            if (!net_tiene_ip()) { net_dhcp(1); scholar_init(); }
            ok_ip = net_tiene_ip();
            if (ok_ip) u_ip_str(net_mi_ip(), ip_txt);
            else u_scpy(ip_txt, "el DHCP no respondió", sizeof(ip_txt));
        }
        diag_linea(7, "2. Dirección IP (DHCP)", ok_ip, ok_ip == -1 ? "" : ip_txt);

        /* Paso 3: DNS */
        int ok_dns = -1;
        if (ok_ip == 1) {
            uint32_t ip_g = 0;
            ok_dns = (net_resolver_dns("google.com", &ip_g) == 0) ? 1 : 0;
        }
        diag_linea(9, "3. DNS (nombres web)", ok_dns, ok_dns == 1 ? "google.com encontrado" : (ok_dns == 0 ? "no responde" : ""));

        /* Paso 4: pasarela de ARGOS */
        int ok_gw = -1;
        if (ok_ip == 1) ok_gw = (scholar_probar_salud() == 0) ? 1 : 0;
        diag_linea(11, "4. Pasarela de ARGOS", ok_gw, scholar_gateway_str());

        /* Consejo según el primer paso que falló */
        const char *c1 = "", *c2 = "", *c3 = "";
        if (!ok_nic) {
            c1 = "La máquina virtual no tiene tarjeta de red compatible.";
            c2 = "Apágala y en Configuración -> Red elige: Conectado a NAT,";
            c3 = "tipo de adaptador Intel PRO/1000 MT Desktop.";
        } else if (ok_ip != 1) {
            c1 = "La red de la máquina virtual no entrega dirección IP.";
            c2 = "Revisa que el adaptador esté en NAT y el cable conectado,";
            c3 = "y luego vuelve a probar con la tecla R.";
        } else if (ok_gw != 1 && !scholar_gateway_en_nube()) {
            c1 = "La pasarela de tu PC está apagada. En Windows ejecuta"; 
            c2 = "Instalar_ArgosOS.bat (carpeta ArgosOS_Windows), una vez.";
            c3 = "Si ya está abierta: activa localhost en VirtualBox (LEEME).";
        } else if (ok_gw != 1) {
            c1 = "La pasarela en la nube no responde.";
            c2 = ok_dns == 1 ? "Revisa que el servidor de la nube esté encendido."
                             : "El DNS falla: revisa el Internet de tu PC.";
            c3 = "Con la tecla C puedes volver a la pasarela local (auto).";
        } else {
            c1 = "¡Todo funciona! Ya puedes usar Google Académico y YouTube.";
        }
        kvga_texto_en(9, 14, kcol_acento(), "Qué hacer:");
        kvga_texto_en(9, 16, ok_gw == 1 ? kcol_ok() : kcol_caja(), c1);
        kvga_texto_en(9, 17, kcol_caja(), c2);
        kvga_texto_en(9, 18, kcol_caja(), c3);

        if (aviso[0]) { barra_inferior(aviso, 1); aviso[0] = '\0'; }
        else barra_inferior("R: Probar de nuevo | C: Cambiar pasarela | ESC: Volver", 0);
        kset_cursor(9, 19);   /* cursor fuera de la tabla de resultados */

        int k = teclado_getkey();
        if (k == KEY_ESC || k == KEY_ENTER) break;
        if (k == 'c' || k == 'C') {
            char nueva[64];
            u_scpy(nueva, scholar_gateway_en_nube() ? scholar_gateway_str() : "auto", sizeof(nueva));
            if (popup_entrada("Pasarela (auto = la de tu PC)", "Dirección: ", nueva, sizeof(nueva)) && nueva[0]) {
                const char *err = 0;
                if (scholar_configurar_pasarela(nueva, &err) != 0)
                    u_scpy(aviso, err ? err : "Dirección inválida.", sizeof(aviso));
                else if (err)
                    u_scpy(aviso, "Pasarela cambiada, pero no se guardó (inicia como admin).", sizeof(aviso));
                else
                    u_scpy(aviso, "Pasarela cambiada y guardada en pasarela.cfg.", sizeof(aviso));
            }
        }
        /* Cualquier otra tecla (incluida R) repite la prueba */
    }
}

/* ---------- Submenu de Internet (Servicios Educativos) ---------- */
static void ui_menu_internet(void) {
    int sel = 0;
    char aviso[76] = "";
    /* N_OPS opciones; el navegador web (Modulo 10) es la número 2 y el
     * servidor web (Modulo 11) la número 7. Con 8 opciones la lista empieza
     * una fila más arriba para que quepa en el recuadro. */
    #define N_OPS 8
    static const char * const ops[N_OPS] = {
        "1. Buscar en Google Académico (Artículos, APA y PDF)",
        "2. Navegador Web en Texto (Buscar cualquier cosa)",
        "3. Ver Videos en YouTube",
        "4. Diccionario Escolar (Español / Inglés)",
        "5. Traductor Rápido (Español / Inglés)",
        "6. Verificar conexión a Internet",
        "7. Servidor Web (ver y subir archivos desde Windows)",
        "8. Volver al Menú Principal"
    };
    static const char * const descs[N_OPS] = {
        "Investiga trabajos científicos, lee sus PDF y guarda citas APA",
        "Busca en Internet y lee las páginas como texto, sin imágenes",
        "Busca y reproduce videos educativos de YouTube",
        "Consulta definiciones claras de palabras en español o inglés",
        "Traduce palabras y frases entre español e inglés al instante",
        "Comprueba la conexión de red y el acceso a los servicios",
        "Pasa archivos de Windows a ArgosOS y muestra tus páginas .html",
        "Regresa a la pantalla principal de ARGOS OS"
    };

    while (1) {
        kvga_barra_titulo("ARGOS - INTERNET EDUCATIVO");
        kvga_limpiar_area(1, 23, kcol_fondo());

        const int x0 = 7, y0 = 2, ancho = 66, alto = 18;
        kvga_dibujar_caja(x0, y0, ancho, alto, kcol_caja(), kcol_borde());
        kvga_texto_en(x0 + 18, y0 + 1, kcol_caja_tit(), "SERVICIOS DE INTERNET DE ARGOS");

        for (int i = 0; i < N_OPS; i++) {
            int y = y0 + 2 + i * 2;
            uint8_t col = (i == sel) ? kcol_sel() : kcol_caja();
            char bg[63];
            for (int c = 0; c < 62; c++) bg[c] = ' ';
            bg[62] = '\0';
            kvga_texto_en(x0 + 2, y, col, bg);
            kvga_texto_en(x0 + 4, y, col, i == sel ? "> " : "  ");
            kvga_texto_en(x0 + 6, y, col, ops[i]);
        }

        kvga_texto_en(6, 20, kcol_acento(), "Info: ");
        kvga_texto_en(12, 20, kcol_fondo(), descs[sel]);

        kvga_texto_en(6, 22, kcol_tenue(), "Pasarela activa: ");
        kvga_texto_en(23, 22, kcol_borde(), scholar_gateway_str());

        if (aviso[0]) {
            barra_inferior(aviso, 1);
            aviso[0] = '\0';
        } else {
            barra_inferior("Flechas Arr/Abj o teclas 1-8: Elegir | Enter: Abrir | ESC: Volver", 0);
        }
        kset_cursor(x0 + 4, y0 + 2 + sel * 2);

        int k = teclado_getkey();
        if (k == KEY_ESC) break;
        else if (k == KEY_UP) sel = (sel + N_OPS - 1) % N_OPS;
        else if (k == KEY_DOWN) sel = (sel + 1) % N_OPS;
        else if (k >= '1' && k < '1' + N_OPS) { sel = k - '1'; k = KEY_ENTER; }

        if (k == KEY_ENTER) {
            if (sel == 0) scholar_abrir_desde_menu();
            else if (sel == 1) navegador_abrir_desde_menu();
            else if (sel == 2) youtube_abrir_desde_menu();
            else if (sel == 3) ui_diccionario_escolar();
            else if (sel == 4) ui_traductor_escolar();
            else if (sel == 5) {
                ui_diagnostico_red();   /* diagnóstico paso a paso */
            } else if (sel == 6) {
                servidor_web_abrir_desde_menu();   /* Modulo 11 */
            } else {
                break;
            }
        }
    }
}
#undef N_OPS

/* ==================== MENU PRINCIPAL CON ÍCONOS ====================
 * Rediseño del Modo Fácil: en lugar de una lista del 1 al 9, el menú es una
 * cuadrícula de íconos dibujados con caracteres de bloque de la tabla
 * VGA (sin modo gráfico: sigue siendo pantalla de texto de 80 x 25).
 *
 * Mejora 12: la cuadrícula pasó de 3 x 3 a 4 x 3 para sumar Buscar,
 * Descargas y Papelera. Los nueve de antes conservan su número (1-9) y los
 * nuevos se abren con su letra (B, D, P).
 *
 *  - Cada ícono ocupa un "mosaico" de 18 columnas x 6 filas:
 *        fila 0      -> tecla del atajo (1-9, B, D, P)
 *        filas 1..4  -> dibujo del ícono (hasta 14 columnas)
 *        fila 5      -> nombre corto de la opción
 *  - Flechas (arriba/abajo/izquierda/derecha), Tab, Inicio y Fin mueven la
 *    selección; Enter abre. Las teclas 1-9 siguen abriendo directamente.
 *
 * Cómo se describe un ícono: tres juegos de 4 cadenas del mismo largo.
 *   g  = forma. Cada letra se traduce a un carácter de la tabla VGA:
 *        '#' bloque lleno   '^' mitad de arriba   '_' mitad de abajo
 *        '[' mitad izquierda ']' mitad derecha    '-' línea
 *        'o' punto          '*' cuadradito        'u' guion bajo _
 *        otro = se escribe tal cual
 *   fg = color del carácter (un dígito hexadecimal 0-F por celda)
 *   bg = color de fondo (0-7 por celda; espacio = fondo del mosaico)
 */

#define ICO_ALTO   4
#define MOS_ANCHO  18      /* columnas por mosaico (Mejora 12: 4 por fila) */
#define MOS_ALTO   6       /* filas por mosaico                   */
#define MOS_X0     4       /* columna del primer mosaico          */
#define MOS_Y0     3       /* fila del primer mosaico             */

typedef struct {
    const char *g[ICO_ALTO];
    const char *fg[ICO_ALTO];
    const char *bg[ICO_ALTO];
} icono_t;

static const icono_t iconos_menu[12] = {
    /* 1. Internet: un globo terráqueo (océano azul y continentes verdes) */
    {{ "  _######_  ",
       " ########## ",
       " ########## ",
       "  ^######^  " },
     { "  99AAA999  ",
       " 9AAAA99AA9 ",
       " 99AA999AA9 ",
       "  999AA999  " },
     { "            ", "            ", "            ", "            " }},

    /* 2. Mis Archivos: una carpeta amarilla con una hoja asomando */
    {{ "_____       ",
       "  _______   ",
       "############",
       "^^^^^^^^^^^^" },
     { "66666       ",
       "  FFFFFFF   ",
       "EEEEEEEEEEEE",
       "EEEEEEEEEEEE" },
     { "            ", "666666666666", "            ", "            " }},

    /* 3. Crear: una hoja en blanco con un signo + verde */
    {{ "     _      ",
       " ---    _#_ ",
       " ---    ^#^ ",
       " --         " },
     { "     F      ",
       "000000  AAA ",
       "000000  AAA ",
       "000000      " },
     { "77777       ",
       "777777      ",
       "777777      ",
       "777777      " }},

    /* B. Buscar (Mejora 12): una lupa con mango café */
    {{ " _##_     ",
       "#    #    ",
       " ^##^#_   ",
       "      ^#_ " },
     { " BBBB     ",
       "B    B    ",
       " BBBB66   ",
       "      666 " },
     { "          ", " 1111     ", "          ", "          " }},

    /* 4. Aplicaciones: cuatro cuadros de colores (como un cajón de apps) */
    {{ "####  ####",
       "^^^^  ^^^^",
       "####  ####",
       "^^^^  ^^^^" },
     { "CCCC  AAAA",
       "CCCC  AAAA",
       "9999  EEEE",
       "9999  EEEE" },
     { "          ", "          ", "          ", "          " }},

    /* 5. Juegos: un control de videojuegos con cruceta y botones */
    {{ " __________ ",
       "  _#_   *   ",
       "  ^#^ *   * ",
       " ^^^    ^^^ " },
     { " 5555555555 ",
       "  FFF   C   ",
       "  FFF A   E ",
       " 555    555 " },
     { "            ",
       "555555555555",
       "555555555555",
       "            " }},

    /* D. Descargas (Mejora 12): una flecha verde que baja a una bandeja */
    {{ "    ##    ",
       "  ######  ",
       "_  ^##^  _",
       "^^^^^^^^^^" },
     { "    AA    ",
       "  AAAAAA  ",
       "7  AAAA  7",
       "7777777777" },
     { "          ", "          ", "          ", "          " }},

    /* P. Papelera (Mejora 12): un tacho gris con tapa y rayas */
    {{ "   _##_   ",
       " ^######^ ",
       "  #]#]#]  ",
       "  ^^^^^^  " },
     { "   7777   ",
       " 77777777 ",
       "  787878  ",
       "  777777  " },
     { "          ", "          ", "          ", "          " }},

    /* 6. Guardar: un disquete azul con su etiqueta blanca */
    {{ "  ####  _",
       "         ",
       " ####### ",
       " ####### " },
     { "  7787  1",
       "         ",
       " FFFFFFF ",
       " FFFFFFF " },
     { "11111111 ",
       "111111111",
       "111111111",
       "111111111" }},

    /* 7. Ajustes: un engranaje con su agujero en el centro */
    {{ "_ _###_ _",
       "^###^###^",
       "_###_###_",
       "^ ^###^ ^" },
     { "777777777",
       "777777777",
       "777777777",
       "777777777" },
     { "         ", "         ", "         ", "         " }},

    /* 8. Consola: una ventana de terminal negra con el cursor >_ */
    {{ "#^^^^^^^^^^#",
       "# >u       #",
       "#          #",
       "^^^^^^^^^^^^" },
     { "777777777777",
       "7 AA       7",
       "7          7",
       "777777777777" },
     { "000000000000",
       "000000000000",
       "000000000000",
       "            " }},

    /* 9. Salir / Apagar: el símbolo de encendido */
    {{ " _^ # ^_ ",
       "#   #   #",
       "^_     _^",
       "  ^^^^^  " },
     { " CC C CC ",
       "C   C   C",
       "CC     CC",
       "  CCCCC  " },
     { "         ", "         ", "         ", "         " }},
};

/* Traduce la letra de la "forma" al carácter de la tabla VGA (CP437) */
static uint8_t icono_glifo(char c) {
    switch (c) {
        case '#': return 0xDB;   /* █ */
        case '^': return 0xDF;   /* ▀ */
        case '_': return 0xDC;   /* ▄ */
        case '[': return 0xDD;   /* ▌ */
        case ']': return 0xDE;   /* ▐ */
        case '-': return 0xC4;   /* ─ */
        case 'o': return 0x07;   /* • */
        case '*': return 0xFE;   /* ■ */
        case 'u': return '_';    /* guion bajo (el '_' ya es ▄) */
        default:  return (uint8_t)c;
    }
}

static int hex_val(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

/* Dibuja el ícono "ic" con su esquina superior izquierda en (x, y).
 * fondo = color de fondo del mosaico (0-7). Si un color del ícono es igual
 * al fondo (por ejemplo, gris sobre el tema claro), se cambia por negro o
 * blanco para que el dibujo no desaparezca. En el tema Retro Verde todo se
 * dibuja en tonos verdes. */
static void dibujar_icono(const icono_t *ic, int x, int y, uint8_t fondo) {
    int verde = (kernel_get_tema() == 2);
    for (int f = 0; f < ICO_ALTO; f++) {
        for (int c = 0; ic->g[f][c]; c++) {
            int fg = hex_val(ic->fg[f][c]);
            int bg = hex_val(ic->bg[f][c]);
            if (fg < 0) fg = 0x0F;
            if (bg < 0 || bg > 7) bg = fondo;     /* sin fondo propio */

            if (verde) {
                /* Colores oscuros (azul, café, rojo oscuro...) -> verde oscuro;
                 * colores claros -> verde brillante. Así el globo conserva
                 * sus continentes aunque todo sea verde. */
                int oscuro = (fg == 0 || fg == 1 || fg == 4 || fg == 6 ||
                              fg == 8 || fg == 9);
                fg = oscuro ? 0x02 : 0x0A;
                if (bg != fondo) bg = (fondo == 0) ? 0x02 : 0x00;
                if (fg == bg) fg = 0x0A;
            } else {
                if (bg == fondo && bg != 0 && ic->bg[f][c] != ' ')
                    bg = 0;                       /* p. ej. disquete azul sobre selección azul */
                if ((fg & 7) == bg && fg != 0x0F)
                    fg = (bg == 0 || bg == 1 || bg == 4 || bg == 5) ? 0x0F : 0x00;
            }
            char ch = ic->g[f][c];
            uint8_t glifo = icono_glifo(ch);
            kvga_poner(x + c, y + f, (uint8_t)((bg << 4) | (fg & 0x0F)), glifo);
        }
    }
}

/* Mejora 12: tecla de cada mosaico, en el orden de la cuadrícula 4 x 3 */
#define N_MOSAICOS 12
#define MOS_COLS   4
static const char teclas_menu[N_MOSAICOS] = {
    '1', '2', '3', 'B',
    '4', '5', 'D', 'P',
    '6', '7', '8', '9'
};

/* Dibuja el mosaico i (0-11): fondo, tecla, ícono centrado y nombre */
static void dibujar_mosaico(int i, int sel, const char *nombre, const char *estado) {
    int col = i % MOS_COLS, fila = i / MOS_COLS;
    int x = MOS_X0 + col * MOS_ANCHO;
    int y = MOS_Y0 + fila * MOS_ALTO;
    uint8_t attr = (i == sel) ? kcol_sel() : kcol_fondo();
    uint8_t fondo = (uint8_t)((attr >> 4) & 0x07);

    /* Fondo del mosaico (el elegido se pinta con el color de selección) */
    char vacio[MOS_ANCHO - 1];
    for (int c = 0; c < MOS_ANCHO - 2; c++) vacio[c] = ' ';
    vacio[MOS_ANCHO - 2] = '\0';
    for (int f = 0; f < MOS_ALTO; f++) kvga_texto_en(x, y + f, attr, vacio);

    /* Número del atajo en la esquina */
    char num[2] = { teclas_menu[i], '\0' };
    kvga_texto_en(x + 1, y, (i == sel) ? attr : kcol_tenue(), num);

    /* Ícono centrado en el mosaico */
    const icono_t *ic = &iconos_menu[i];
    int ancho_ic = u_slen(ic->g[0]);
    dibujar_icono(ic, x + (MOS_ANCHO - 2 - ancho_ic) / 2, y + 1, fondo);

    /* Nombre (y estado, si hay) centrado debajo del ícono */
    char linea[MOS_ANCHO];
    int n = 0;
    for (int k = 0; nombre[k] && n < MOS_ANCHO - 3; k++) linea[n++] = nombre[k];
    linea[n] = '\0';
    int visibles = 0;   /* las letras con tilde ocupan 2 bytes y 1 casilla */
    for (int k = 0; linea[k]; k++) if (((uint8_t)linea[k] & 0xC0) != 0x80) visibles++;
    uint8_t col_nom = (i == sel) ? attr : (uint8_t)((attr & 0xF0) | (kcol_dato() & 0x0F));
    if (estado && estado[0]) {
        /* Con estado, el nombre va en la fila 5 y el estado en la esquina */
        kvga_texto_en(x + MOS_ANCHO - 3 - u_slen(estado), y,
                      (i == sel) ? attr : kcol_aviso(), estado);
    }
    kvga_texto_en(x + (MOS_ANCHO - 2 - visibles) / 2, y + 5, col_nom, linea);
}

int ui_menu_principal(void) {
    int sel = 0;
    int abrir_directo = 0;
    char aviso[76];
    aviso[0] = '\0';

    if (fs_fue_migrado_v1()) {
        u_scpy(aviso, "Disco actualizado a TIC340FS v3 (archivos de hasta 32 KB). Pulsa 6 para guardar.", sizeof(aviso));
    }

    /* Nombre corto que va debajo de cada ícono (mismo orden que la
     * cuadrícula y que teclas_menu) */
    static const char * const nombres[N_MOSAICOS] = {
        "Internet", "Mis Archivos", "Crear Nuevo", "Buscar",
        "Aplicaciones", "Juegos", "Descargas", "Papelera",
        "Guardar", "Ajustes", "Consola", "Salir / Apagar"
    };
    /* Nombre completo y ayuda de la opción elegida */
    static const char * const titulos[N_MOSAICOS] = {
        "Internet (Académico, YouTube, Diccionario)",
        "Mis Archivos y Carpetas",
        "Crear Archivo o Carpeta",
        "Buscar en mis Archivos (por nombre o por texto)",
        "Aplicaciones, Conversor y Administrador de Tareas",
        "Juegos (Snake, 2048 y Ahorcado)",
        "Descargas (páginas y PDF en segundo plano)",
        "Papelera de Reciclaje",
        "Guardar mis Cambios en el Disco",
        "Ajustes (Teclado, Hora, Tema e Internet)",
        "Consola de Comandos (Modo Avanzado)",
        "Cambiar Usuario / Apagar Equipo"
    };
    static const char * const descs[N_MOSAICOS] = {
        "Artículos científicos, páginas web, diccionario y YouTube",
        "Explora, renombra, copia, mueve y busca tus documentos",
        "Crea una nueva carpeta o empieza un archivo de texto",
        "Encuentra un archivo aunque no recuerdes en qué carpeta está",
        "Calculadora, conversor de unidades, agenda y Pomodoro",
        "Diviértete con Snake, 2048 y Ahorcado (guarda récords)",
        "Lo que dejas bajando sigue mientras usas ArgosOS",
        "Lo que borras llega aquí: puedes recuperarlo",
        "Guarda tus archivos y ajustes en el disco (32 KB/archivo)",
        "Cambia teclado, zona horaria, tema visual o red",
        "Terminal completa para comandos técnicos de TIC340",
        "Cierra tu sesión, reinicia o apaga con seguridad"
    };

    while (1) {
        kvga_barra_titulo("ARGOS OS - MENÚ PRINCIPAL");
        kvga_limpiar_area(1, 23, kcol_fondo());

        /* Fila 1: institución y servidor web; fila 2: usuario y red */
        kvga_texto_en(4, 1, kcol_titulo(), "TECNOLÓGICO UNIVERSITARIO ARGOS");
        if (servidor_web_activo())   /* Mejora 8: proceso en segundo plano */
            kvga_texto_en(44, 1, kcol_ok(), "Servidor web: encendido (:47880)");

        kvga_texto_en(4, 2, kcol_acento(), "Usuario: ");
        kvga_texto_en(13, 2, kcol_aviso(), kernel_usuario_nombre_completo());
        kvga_texto_en(37, 2, kcol_tenue(), "|  Red: ");
        if (net_tiene_ip()) {
            char ip_s[20];
            u_ip_str(net_mi_ip(), ip_s);
            kvga_texto_en(45, 2, kcol_ok(), "Conectado (");
            kvga_texto_en(56, 2, kcol_dato(), ip_s);
            kvga_texto_en(56 + u_slen(ip_s), 2, kcol_ok(), ")");
        } else {
            kvga_texto_en(45, 2, kcol_aviso(), "Desconectada (Ajustes)");
        }

        /* Filas 3..20: la cuadrícula de 4 x 3 íconos */
        char est_desc[16], est_pap[16];
        for (int i = 0; i < N_MOSAICOS; i++) {
            const char *estado = 0;
            char t = teclas_menu[i];
            if (t == '6' && fs_hay_cambios()) estado = "¡Pendiente!";
            else if ((t == '3' || t == '6') && fs_get_rol() == ROL_INVITADO) estado = "Solo lectura";
            else if (t == 'D' && (descargas_trabajando() || descargas_en_cola() > 0)) {
                /* Mejora 9: cuántas descargas faltan (la actual + las de la cola) */
                u_uint_str((uint32_t)(descargas_en_cola() + (descargas_trabajando() ? 1 : 0)), est_desc);
                int p = u_slen(est_desc);
                const char *f = " pend.";
                for (int k = 0; f[k]; k++) est_desc[p++] = f[k];
                est_desc[p] = '\0';
                estado = est_desc;
            } else if (t == 'P') {
                int n = fs_papelera_ocupacion();   /* Mejora 10 */
                if (n > 0) {
                    u_uint_str((uint32_t)n, est_pap);
                    int p = u_slen(est_pap);
                    const char *f = " dentro";
                    for (int k = 0; f[k]; k++) est_pap[p++] = f[k];
                    est_pap[p] = '\0';
                    estado = est_pap;
                }
            }
            dibujar_mosaico(i, sel, nombres[i], estado);
        }

        /* Filas 21-22: nombre completo y ayuda de la opción elegida */
        kvga_texto_en(4, 21, kcol_acento(), "> ");
        kvga_texto_en(6, 21, kcol_titulo(), titulos[sel]);
        kvga_texto_en(6, 22, kcol_fondo(), descs[sel]);

        /* Fila 23: recursos del sistema */
        int usados = 0, a = 0, d = 0;
        fs_contar_nodos(&usados, &a, &d, 0);
        char ram_s[12], k_s[12], u_s[12];
        u_uint_str(mem_ram_mb(), ram_s);
        u_uint_str(mem_kernel_kb(), k_s);
        u_uint_str((uint32_t)usados, u_s);
        kvga_texto_en(4, 23, kcol_tenue(), "Recursos: Kernel ");
        kvga_texto_en(21, 23, kcol_ok(), k_s);
        kvga_texto_en(21 + u_slen(k_s), 23, kcol_tenue(), " KB | RAM ");
        int px = 21 + u_slen(k_s) + 10;
        kvga_texto_en(px, 23, kcol_fondo(), ram_s);
        kvga_texto_en(px + u_slen(ram_s), 23, kcol_tenue(), " MB | Archivos: ");
        px += u_slen(ram_s) + 16;
        kvga_texto_en(px, 23, kcol_dato(), u_s);
        kvga_texto_en(px + u_slen(u_s), 23, kcol_tenue(), "/" MAX_NODOS_TXT " (32KB)");

        if (aviso[0]) {
            barra_inferior(aviso, 1);
            aviso[0] = '\0';
        } else {
            barra_inferior("Flechas: moverse | Enter: abrir | 1-9, B, D, P: abrir directo", 0);
        }
        /* El cursor parpadea sobre la tecla del ícono elegido */
        kset_cursor(MOS_X0 + (sel % MOS_COLS) * MOS_ANCHO + 1, MOS_Y0 + (sel / MOS_COLS) * MOS_ALTO);

        /* Si se pulsó un número, primero se muestra el ícono elegido
         * resaltado y luego se abre (en la vuelta anterior del ciclo). */
        int k;
        if (abrir_directo) { abrir_directo = 0; k = KEY_ENTER; }
        else k = teclado_getkey();
        if (k == KEY_RIGHT || k == KEY_TAB) sel = (sel + 1) % N_MOSAICOS;
        else if (k == KEY_LEFT)  sel = (sel + N_MOSAICOS - 1) % N_MOSAICOS;
        else if (k == KEY_DOWN)  sel = (sel + MOS_COLS) % N_MOSAICOS;
        else if (k == KEY_UP)    sel = (sel + N_MOSAICOS - MOS_COLS) % N_MOSAICOS;
        else if (k == KEY_HOME)  sel = 0;
        else if (k == KEY_END)   sel = N_MOSAICOS - 1;
        else {
            /* Atajo directo: 1-9 o la letra del ícono (b, d, p) */
            int tk = (k >= 'a' && k <= 'z') ? k - 32 : k;
            int hallado = -1;
            for (int i = 0; i < N_MOSAICOS; i++) if (teclas_menu[i] == tk) hallado = i;
            if (hallado >= 0) { sel = hallado; abrir_directo = 1; continue; }
        }

        if (k == KEY_ENTER) {
            char t = teclas_menu[sel];
            if (t == 'B') {
                ui_buscador();                    /* Mejora 11 */
            } else if (t == 'D') {
                descargas_pantalla();             /* Mejora 9 */
            } else if (t == 'P') {
                ui_papelera();                    /* Mejora 10 */
            } else if (t == '1') {
                ui_menu_internet();
            } else if (t == '2') {
                ui_explorador_archivos();
            } else if (t == '3') {
                if (fs_get_rol() == ROL_INVITADO) {
                    u_scpy(aviso, "Modo Invitado: solo tienes permiso de lectura.", sizeof(aviso));
                } else {
                    int tipo = popup_elegir_crear();
                    if (tipo == 1) {
                        char nom[33] = "";
                        if (popup_entrada("Crear o Editar Archivo", "Nombre (ej. tarea.txt): ", nom, 32) && nom[0]) {
                            ui_editar_archivo_nuevo(nom, aviso, sizeof(aviso));
                        }
                    } else if (tipo == 2) {
                        char nom[33] = "";
                        if (popup_entrada("Crear Nueva Carpeta", "Nombre de la carpeta: ", nom, 32) && nom[0]) {
                            const char *err = 0;
                            if (fs_mkdir_silencioso(nom, &err) >= 0) {
                                u_scpy(aviso, "Carpeta creada. Ábrela en Mis Archivos o guarda con Guardar (6).", sizeof(aviso));
                            } else {
                                u_scpy(aviso, err ? err : "No se pudo crear la carpeta.", sizeof(aviso));
                            }
                        }
                    }
                }
            } else if (t == '4') {
                apps_menu();
            } else if (t == '5') {
                juegos_menu();
            } else if (t == '6') {
                const char *err = 0;
                if (fs_save_silencioso(&err) == 0) {
                    u_scpy(aviso, "¡Listo! Tus archivos y ajustes quedaron guardados en el disco.", sizeof(aviso));
                } else {
                    u_scpy(aviso, err ? err : "No se pudo guardar en el disco.", sizeof(aviso));
                }
            } else if (t == '7') {
                ui_ajustes();
            } else if (t == '8') {
                return 0; /* ir a consola avanzada */
            } else if (t == '9') {
                int r = ui_menu_salir();
                if (r > 0) return r;
            }
        }
    }
}
