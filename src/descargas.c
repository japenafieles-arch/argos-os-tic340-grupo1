/*
 * Mejora 9: Cola de descargas en segundo plano
 *           (Clase 13: procesos y estados; Clase 17: comunicación entre
 *            procesos, productor-consumidor y semáforos).
 *
 * Qué ve el usuario:
 *   En el navegador, en Google Académico o en la pantalla Descargas elige
 *   "Descargar después" (tecla A o N). La página o el PDF entra a una cola
 *   y el usuario sigue usando ArgosOS (escribe, juega, lee). Un proceso de
 *   fondo la va bajando pantalla por pantalla, la guarda como texto en la
 *   carpeta /Descargas y avisa en la barra de arriba cuando termina.
 *
 * Cómo funciona por dentro (problema del productor-consumidor):
 *
 *     PRODUCTOR (shell, PID 3)                 CONSUMIDOR ("descargas")
 *     wait(vacios)    ¿hay lugar?              wait(llenos)   ¿hay trabajo?
 *     wait(mutex)                              wait(mutex)
 *       bufer[entrada] = pedido                  pedido = bufer[salida]
 *       entrada = (entrada + 1) % 6              salida = (salida + 1) % 6
 *     signal(mutex)                            signal(mutex)
 *     signal(llenos)  "hay uno más"            signal(vacios) "hay un lugar"
 *                                              ... descargar y guardar ...
 *
 *   - Si la cola está llena (vacios = 0), el productor se BLOQUEA en
 *     wait(vacios) hasta que el consumidor saque un pedido.
 *   - Si la cola está vacía (llenos = 0), el consumidor se BLOQUEA en
 *     wait(llenos): no gasta CPU preguntando a cada rato.
 *   - mutex impide que los dos muevan los índices del búfer a la vez.
 *
 * ArgosOS es monotarea con multitarea cooperativa: el consumidor recibe un
 * turno corto cada vez que la CPU queda ociosa (reloj_hlt). En cada turno
 * hace UN paso (pedir una pantalla, revisar si llegó, guardar) y devuelve
 * el control, así el usuario no nota que hay una descarga en curso.
 */
#include <stdint.h>
#include "descargas.h"
#include "semaforo.h"
#include "proc.h"
#include "reloj.h"
#include "net.h"
#include "scholar.h"
#include "navegador.h"
#include "fs.h"
#include "teclado.h"
#include "audit.h"
#include "recordatorio.h"

#define COLS 80

extern void kprint(const char *s);
extern void kputc(char c);
extern void kset_color(uint8_t c);
extern void kprint_dec(uint32_t v);
extern void kclear(void);
extern void kvga_texto_en(int x, int y, uint8_t color, const char *s);
extern void kvga_put_cell(int x, int y, uint8_t ch, uint8_t color);
extern void kvga_dibujar_caja(int x0, int y0, int ancho, int alto, uint8_t fondo, uint8_t borde);
extern void kvga_barra_titulo(const char *t);
extern void kvga_limpiar_area(int y_ini, int y_fin, uint8_t color);
extern void kset_cursor(int x, int y);
extern const char *kernel_usuario_corto(void);
extern uint8_t kcol_fondo(void);
extern uint8_t kcol_sel(void);
extern uint8_t kcol_acento(void);
extern uint8_t kcol_titulo(void);
extern uint8_t kcol_ok(void);
extern uint8_t kcol_aviso(void);
extern uint8_t kcol_tenue(void);
extern uint8_t kcol_dato(void);
extern uint8_t kcol_caja(void);
extern uint8_t kcol_borde(void);
extern uint8_t kcol_caja_tit(void);
extern uint8_t kcol_barra(void);

/* ======================================================================
 *  Datos compartidos: el búfer circular y sus tres semáforos
 * ====================================================================== */
typedef struct {
    uint8_t tipo;          /* DESC_WEB o DESC_PDF */
    uint8_t por_id;        /* 1 = ref es un ID corto de la pasarela */
    char    ref[200];      /* dirección escrita o ID */
    char    titulo[64];    /* lo que ve el usuario (UTF-8) */
} pedido_t;

static pedido_t   bufer[DESC_N];
static int        entrada = 0;     /* dónde deja el productor */
static int        salida  = 0;     /* de dónde saca el consumidor */
static int        en_bufer = 0;    /* pedidos guardados ahora (solo para mostrar) */
static semaforo_t vacios, llenos, mutex;

/* ======================================================================
 *  Estado del consumidor (proceso de fondo "descargas")
 * ====================================================================== */
enum { C_SIN_TRABAJO, C_BLOQ_LLENOS, C_PEDIR, C_ESPERANDO_RED };

static int      slot_cons = -1;        /* su posición en la tabla de PCB */
static int      c_estado = C_SIN_TRABAJO;
static int      iniciado = 0;
static pedido_t actual;
static int      c_pant = 1, c_pants = 0;
static uint32_t c_gen = 0;             /* para saber si la red sigue siendo suya */
static int      c_reintentos = 0;
static uint32_t c_no_antes = 0;        /* no reintentar antes de este tic */
static char     c_rx[16384];           /* respuesta de la pasarela (una pantalla) */
static char     c_doc[MAX_ARCHIVO];    /* el documento que se va armando */
static int      c_len = 0;
static int      c_recortado = 0;
static char     c_motivo[48];          /* qué está haciendo (para la pantalla) */

static int      pausa_usuario = 0;     /* tecla P */
static int      pausa_video = 0;       /* YouTube está usando la red */

#define DESC_HECHAS 8
typedef struct {
    char titulo[64];
    char archivo[33];
    int  ok;
    char nota[48];
    uint32_t bytes;
} hecho_t;
static hecho_t  hechas[DESC_HECHAS];
static int      n_hechas = 0;
static uint32_t total_ok = 0, total_fallas = 0;

/* ---------- Utilidades de texto ---------- */
static int d_len(const char *s) { int n = 0; while (s && s[n]) n++; return n; }

/* Letras visibles de un texto UTF-8 (la ó ocupa 2 bytes y 1 casilla) */
static int d_vis(const char *s) {
    int n = 0;
    for (int i = 0; s && s[i]; i++) if (((uint8_t)s[i] & 0xC0) != 0x80) n++;
    return n;
}

static void d_cpy(char *d, const char *s, int max) {
    int i = 0;
    while (s && s[i] && i < max - 1) { d[i] = s[i]; i++; }
    d[i] = '\0';
}

static void d_cat(char *d, const char *s, int max) {
    int p = d_len(d);
    for (int i = 0; s && s[i] && p < max - 1; i++) d[p++] = s[i];
    d[p] = '\0';
}

static void d_num(uint32_t v, char *out) {
    char t[12]; int n = 0;
    do { t[n++] = (char)('0' + v % 10u); v /= 10u; } while (v);
    for (int i = 0; i < n; i++) out[i] = t[n - 1 - i];
    out[n] = '\0';
}

static void d_cat_num(char *d, uint32_t v, int max) {
    char t[12];
    d_num(v, t);
    d_cat(d, t, max);
}

static int d_empieza(const char *s, const char *p) {
    while (*p) { if (*s++ != *p++) return 0; }
    return 1;
}

static int d_atoi(const char *s, int len) {
    int v = 0;
    for (int i = 0; i < len && s[i] >= '0' && s[i] <= '9'; i++) v = v * 10 + (s[i] - '0');
    return v;
}

/* "nombre.txt" en "x KB" */
static void d_kb(uint32_t bytes, char *out) {
    uint32_t kb10 = (bytes * 10u + 512u) / 1024u;
    char t[12];
    d_num(kb10 / 10u, t);
    d_cpy(out, t, 16);
    d_cat(out, ".", 16);
    t[0] = (char)('0' + kb10 % 10u); t[1] = '\0';
    d_cat(out, t, 16);
    d_cat(out, " KB", 16);
}

/* ======================================================================
 *  Arranque: semáforos, PCB del consumidor y turno en el tiempo ocioso
 * ====================================================================== */
static void consumidor_turno(void);

void descargas_init(void) {
    if (iniciado) return;
    sem_iniciar(&vacios, "vacios", DESC_N);   /* N lugares libres */
    sem_iniciar(&llenos, "llenos", 0);        /* 0 pedidos esperando */
    sem_iniciar(&mutex,  "mutex",  1);        /* libre */
    slot_cons = proc_fondo_crear("descargas");
    c_estado = C_SIN_TRABAJO;
    if (slot_cons >= 0) proc_fondo_estado(slot_cons, PROC_LISTO);   /* NUEVO -> LISTO */
    reloj_agregar_tarea_ociosa(consumidor_turno);
    iniciado = 1;
    sem_bitacora_anotar("sistema", "cola creada: vacios=6 llenos=0 mutex=1");
}

int descargas_en_cola(void) {
    return en_bufer;
}

int descargas_trabajando(void) {
    return c_estado == C_PEDIR || c_estado == C_ESPERANDO_RED;
}

void descargas_pausa_video(int on) {
    pausa_video = on;
}

/* ======================================================================
 *  PRODUCTOR: el usuario agrega un pedido a la cola
 * ====================================================================== */
static void (*dibujar_mientras_espera)(void) = 0;   /* pantalla abierta */

static void barra_espera(void) {
    char v[81];
    for (int i = 0; i < COLS; i++) v[i] = ' ';
    v[COLS] = '\0';
    kvga_texto_en(0, 24, 0x4F, v);
    kvga_texto_en(1, 24, 0x4F, pausa_usuario
        ? "Cola llena (6/6) y descargador en pausa. P: reanudar | Esc: cancelar"
        : "Cola llena (6/6): esperando lugar... (productor BLOQUEADO) | Esc: cancelar");
}

int descargas_encolar(int tipo, int por_id, const char *ref, const char *titulo, const char **err_out) {
    if (!iniciado) descargas_init();
    if (!ref || !ref[0]) {
        if (err_out) *err_out = "Falta la dirección de la página.";
        return -1;
    }
    if (fs_get_rol() == ROL_INVITADO) {
        if (err_out) *err_out = "Modo Invitado: no puedes descargar archivos.";
        return -1;
    }
    if (!net_tiene_ip()) {
        if (err_out) *err_out = "Sin Internet: revisa Ajustes o Internet -> Diagnóstico.";
        return -1;
    }

    /* 1) wait(vacios): ¿queda un lugar en el búfer? */
    if (!sem_wait(&vacios, PROC_SLOT_SHELL)) {
        /* Cola llena: la shell queda BLOQUEADA en la cola del semáforo.
         * Mientras tanto la CPU sigue dando turnos al consumidor (reloj_hlt),
         * que es quien hará signal(vacios) al sacar un pedido. */
        while (sem_esperando(&vacios, PROC_SLOT_SHELL)) {
            if (dibujar_mientras_espera) dibujar_mientras_espera();
            barra_espera();
            int k = teclado_poll_key();
            if (k == KEY_ESC) {
                sem_cancelar_espera(&vacios, PROC_SLOT_SHELL);
                return 1;
            }
            if ((k == 'p' || k == 'P') && pausa_usuario) {
                pausa_usuario = 0;
                sem_bitacora_anotar("usuario", "reanuda el descargador");
            }
            for (int i = 0; i < 10; i++) reloj_hlt();   /* ~0,1 s */
        }
        proc_cambiar_estado(PROC_SLOT_SHELL, PROC_EJEC);   /* LISTO -> EJECUCIÓN */
    }

    /* 2) wait(mutex): entrar a la sección crítica */
    while (!sem_wait(&mutex, PROC_SLOT_SHELL)) {
        while (sem_esperando(&mutex, PROC_SLOT_SHELL)) reloj_hlt();
    }
    proc_cambiar_estado(PROC_SLOT_SHELL, PROC_EJEC);

    /* 3) Sección crítica: dejar el pedido en el búfer circular */
    pedido_t *p = &bufer[entrada];
    p->tipo = (uint8_t)tipo;
    p->por_id = (uint8_t)(por_id ? 1 : 0);
    d_cpy(p->ref, ref, sizeof(p->ref));
    d_cpy(p->titulo, (titulo && titulo[0]) ? titulo : ref, sizeof(p->titulo));
    entrada = (entrada + 1) % DESC_N;
    en_bufer++;

    /* 4) signal(mutex) y signal(llenos): "hay un pedido más" */
    sem_signal(&mutex, PROC_SLOT_SHELL);
    sem_signal(&llenos, PROC_SLOT_SHELL);
    audit_registrar(LOG_INFO, kernel_usuario_corto(), "DESCARGA", p->titulo);
    return 0;
}

/* ======================================================================
 *  CONSUMIDOR: un paso corto en cada turno
 * ====================================================================== */
static void anotar_hecho(int ok, const char *archivo, const char *nota) {
    if (n_hechas == DESC_HECHAS) {                 /* se olvida la más vieja */
        for (int i = 1; i < DESC_HECHAS; i++) hechas[i - 1] = hechas[i];
        n_hechas--;
    }
    hecho_t *h = &hechas[n_hechas++];
    d_cpy(h->titulo, actual.titulo, sizeof(h->titulo));
    d_cpy(h->archivo, archivo ? archivo : "", sizeof(h->archivo));
    d_cpy(h->nota, nota ? nota : "", sizeof(h->nota));
    h->ok = ok;
    h->bytes = ok ? (uint32_t)c_len : 0;
    if (ok) total_ok++; else total_fallas++;
}

/* Saca un pedido del búfer (después de pasar wait(llenos)) */
static void tomar_pedido(void) {
    proc_fondo_estado(slot_cons, PROC_EJEC);
    /* wait(mutex): con multitarea cooperativa nunca hay que esperar aquí,
     * porque el productor no suelta la CPU dentro de su sección crítica.
     * Igual se pide, como manda el algoritmo. */
    if (!sem_wait(&mutex, slot_cons)) return;     /* se reintenta en el próximo turno */
    actual = bufer[salida];
    salida = (salida + 1) % DESC_N;
    en_bufer--;
    sem_signal(&mutex, slot_cons);
    sem_signal(&vacios, slot_cons);               /* "quedó un lugar libre" */

    c_pant = 1; c_pants = 0; c_len = 0; c_recortado = 0;
    c_reintentos = 0; c_no_antes = 0;
    c_doc[0] = '\0';
    d_cpy(c_motivo, "Conectando con la pasarela...", sizeof(c_motivo));
    c_estado = C_PEDIR;
}

/* Arma "/web/read?url=...&p=N[&pdf=1]" o "/web/read?id=...&p=N" */
static void armar_ruta(char *ruta, int max) {
    char tmp[240];
    d_cpy(ruta, "/web/read?", max);
    if (actual.por_id) {
        d_cat(ruta, "id=", max);
        d_cat(ruta, actual.ref, max);
    } else {
        d_cat(ruta, "url=", max);
        navegador_a_url(actual.ref, tmp, sizeof(tmp));
        d_cat(ruta, tmp, max);
    }
    d_cat(ruta, "&p=", max);
    d_cat_num(ruta, (uint32_t)c_pant, max);
    if (actual.tipo == DESC_PDF) d_cat(ruta, "&pdf=1", max);
}

/* Nombre del archivo a partir del título (en glifos VGA): letras y
 * números, '_' en lugar de espacios y sin tildes (á -> a, ñ -> n). */
static char sin_tilde(uint8_t c) {
    switch (c) {
        case 0xA0: case 0x9B: return 'a';
        case 0x82: case 0x90: return 'e';
        case 0xA1: case 0x9C: return 'i';
        case 0xA2: case 0x9D: return 'o';
        case 0xA3: case 0x9E: case 0x81: case 0x9A: return 'u';
        case 0xA4: case 0xA5: return 'n';
        default: return 0;
    }
}

static void nombre_desde_titulo(const char *titulo, char *out) {
    int n = 0, guion = 0;
    for (int i = 0; titulo[i] && n < 22; i++) {
        uint8_t c = (uint8_t)titulo[i];
        /* "Guayaquil - Wikipedia, la enciclopedia libre" -> "Guayaquil":
         * lo que va después de " - " o " | " suele ser el nombre del sitio */
        if (c == ' ' && n >= 3 && (titulo[i + 1] == '-' || titulo[i + 1] == '|') && titulo[i + 2] == ' ') break;
        char e = 0;
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')) e = (char)c;
        else if (c >= 0x80) e = sin_tilde(c);
        else if (n > 0 && !guion) { out[n++] = '_'; guion = 1; continue; }
        if (e) { out[n++] = e; guion = 0; }
    }
    while (n > 0 && out[n - 1] == '_') n--;
    if (n == 0) { d_cpy(out, "descarga", 24); n = 8; }
    out[n] = '\0';
}

/* Guarda c_doc en /Descargas con un nombre que no pise otro archivo */
static void guardar_documento(void) {
    const char *err = 0;
    int16_t dir = fs_dir_raiz("Descargas", 1, &err);
    if (dir < 0) {
        anotar_hecho(0, "", err ? err : "No se pudo crear /Descargas");
        return;
    }
    char base[24], nombre[33];
    nombre_desde_titulo(actual.titulo, base);
    static char prueba[8];
    for (int n = 1; n < 100; n++) {
        d_cpy(nombre, base, sizeof(nombre));
        if (n > 1) { d_cat(nombre, "_", sizeof(nombre)); d_cat_num(nombre, (uint32_t)n, sizeof(nombre)); }
        d_cat(nombre, actual.tipo == DESC_PDF ? "_pdf.txt" : ".txt", sizeof(nombre));
        if (fs_leer_en_dir(dir, nombre, prueba, sizeof(prueba)) == -1) break;   /* libre */
    }
    if (fs_guardar_en_dir(dir, nombre, c_doc, &err) != 0) {
        anotar_hecho(0, nombre, err ? err : "No se pudo guardar");
        return;
    }
    char nota[48] = "";
    char kb[16];
    d_kb((uint32_t)c_len, kb);
    d_cpy(nota, kb, sizeof(nota));
    d_cat(nota, c_recortado ? ", recortado a 32 KB" : "", sizeof(nota));
    anotar_hecho(1, nombre, nota);

    /* Aviso en la barra de arriba, esté donde esté el usuario */
    char aviso[64] = "Lista ";
    d_cat(aviso, nombre, sizeof(aviso));
    d_cat(aviso, " en /Descargas", sizeof(aviso));
    recordatorio_avisar(aviso);
}

static void fallo(const char *nota) {
    anotar_hecho(0, "", nota);
    char aviso[64] = "No se pudo bajar: ";
    d_cat(aviso, actual.titulo, sizeof(aviso));
    recordatorio_avisar(aviso);
    c_estado = C_SIN_TRABAJO;
}

/* Agrega una línea (ya en glifos VGA) al documento; 0 si no cabe */
static int doc_agregar(const char *s, int len) {
    if (c_len + len + 2 >= MAX_ARCHIVO - 80) return 0;
    for (int i = 0; i < len; i++) c_doc[c_len++] = s[i];
    c_doc[c_len++] = '\n';
    c_doc[c_len] = '\0';
    return 1;
}

/* Procesa la respuesta de una pantalla. 1 = terminó el documento */
static int procesar_pantalla(int n) {
    c_rx[n] = '\0';
    int ini = -1;
    for (int i = 0; i + 3 < n; i++)
        if (c_rx[i] == '\r' && c_rx[i + 1] == '\n' && c_rx[i + 2] == '\r' && c_rx[i + 3] == '\n') { ini = i + 4; break; }
    if (ini < 0) return -1;

    int en_texto = 0, pages = 1;
    char linea[COLS + 4];
    int i = ini;
    while (i < n) {
        int j = i;
        while (j < n && c_rx[j] != '\n') j++;
        int l = j - i;
        if (l > 0 && c_rx[i + l - 1] == '\r') l--;
        const char *ln = c_rx + i;
        i = j + 1;
        if (l == 3 && ln[0] == 'E' && ln[1] == 'N' && ln[2] == 'D') break;
        if (en_texto) {
            navegador_copiar_vga(linea, COLS, ln, l);
            if (!doc_agregar(linea, d_len(linea))) { c_recortado = 1; return 1; }
            continue;
        }
        if (l == 4 && d_empieza(ln, "TEXT")) {
            en_texto = 1;
            if (c_pant == 1) doc_agregar("", 0);          /* línea en blanco tras el encabezado */
        } else if (d_empieza(ln, "TITLE: ") && c_pant == 1) {
            /* El título real reemplaza a la dirección escrita */
            navegador_copiar_vga(linea, COLS, ln + 7, l - 7);
            if (d_empieza(linea, "Enlace caducado")) return -2;
            if (d_empieza(linea, "No se pudo abrir")) return -3;
            d_cpy(actual.titulo, linea, sizeof(actual.titulo));   /* glifos VGA */
            doc_agregar(linea, d_len(linea));
        } else if (d_empieza(ln, "URL: ") && c_pant == 1) {
            navegador_copiar_vga(linea, COLS, ln + 5, l - 5);
            doc_agregar(linea, d_len(linea));
        } else if (d_empieza(ln, "PAGES: ")) {
            pages = d_atoi(ln + 7, l - 7);
        }
    }
    if (!en_texto) return -1;
    c_pants = pages < 1 ? 1 : pages;
    return c_pant >= c_pants;
}

static void consumidor_turno(void) {
    if (!iniciado || slot_cons < 0) return;
    if (pausa_usuario) {                 /* en pausa: no saca ni descarga nada */
        if (c_estado != C_BLOQ_LLENOS) proc_fondo_estado(slot_cons, PROC_LISTO);
        return;
    }
    uint32_t t0 = reloj_ticks();

    switch (c_estado) {
    case C_SIN_TRABAJO:
        /* wait(llenos): ¿hay algún pedido? Si no, se bloquea y ya no
         * vuelve a mirar hasta que el productor haga signal(llenos). */
        proc_fondo_estado(slot_cons, PROC_EJEC);
        if (sem_wait(&llenos, slot_cons)) tomar_pedido();
        else { c_estado = C_BLOQ_LLENOS; d_cpy(c_motivo, "", sizeof(c_motivo)); }
        break;

    case C_BLOQ_LLENOS:
        /* Bloqueado: no hace nada. Solo sale cuando signal(llenos) lo
         * saca de la cola del semáforo (su PCB pasa a LISTO). */
        if (!sem_esperando(&llenos, slot_cons)) tomar_pedido();
        break;

    case C_PEDIR: {
        if (pausa_usuario || pausa_video) return;
        if (net_red_ocupada_primer_plano()) return;   /* el usuario usa la red: esperar */
        if (c_no_antes && (int32_t)(reloj_ticks() - c_no_antes) < 0) return;
        proc_fondo_estado(slot_cons, PROC_EJEC);
        char ruta[320];
        armar_ruta(ruta, sizeof(ruta));
        int r = net_http_async_iniciar_fondo(scholar_gateway_host(), scholar_gateway_port(),
                                             ruta, c_rx, (int)sizeof(c_rx) - 1, &c_gen);
        if (r == -9) { proc_fondo_estado(slot_cons, PROC_LISTO); return; }
        if (r < 0) {
            c_reintentos++;
            if (c_reintentos >= 3) { fallo("La pasarela no responde"); break; }
            c_no_antes = reloj_ticks() + (uint32_t)(500 * c_reintentos);   /* 5 s, 10 s */
            d_cpy(c_motivo, "La pasarela no responde; reintentando...", sizeof(c_motivo));
            proc_fondo_estado(slot_cons, PROC_BLOQ);
            break;
        }
        d_cpy(c_motivo, "Descargando...", sizeof(c_motivo));
        c_estado = C_ESPERANDO_RED;
        proc_fondo_estado(slot_cons, PROC_BLOQ);      /* espera E/S (la red) */
        break;
    }

    case C_ESPERANDO_RED: {
        if (!net_http_async_es_mia(c_gen)) {
            /* El usuario abrió algo en Internet y la red pasó a primer
             * plano: se repite esta pantalla más tarde. */
            c_estado = C_PEDIR;
            c_no_antes = reloj_ticks() + 50u;
            d_cpy(c_motivo, "En pausa: estás usando Internet", sizeof(c_motivo));
            proc_fondo_estado(slot_cons, PROC_LISTO);
            break;
        }
        if (!net_http_async_avanzar()) break;            /* sigue llegando */
        proc_fondo_estado(slot_cons, PROC_EJEC);
        int code = 0;
        int n = net_http_async_resultado(&code);
        int fin = (n > 0 && code == 200) ? procesar_pantalla(n) : -1;
        if (fin == -2) { fallo("El enlace caducó (repite la búsqueda)"); break; }
        if (fin == -3) { fallo("La página no se pudo abrir"); break; }
        if (fin < 0) {
            c_reintentos++;
            if (c_reintentos >= 3) { fallo("La pasarela no respondió bien"); break; }
            c_no_antes = reloj_ticks() + (uint32_t)(300 * c_reintentos);
            c_estado = C_PEDIR;
            proc_fondo_estado(slot_cons, PROC_LISTO);
            break;
        }
        c_reintentos = 0;
        if (fin == 1) {
            if (c_recortado) doc_agregar("[ArgosOS guarda hasta 32 KB por archivo: el resto no se descargó]", 66);
            guardar_documento();
            c_estado = C_SIN_TRABAJO;                     /* buscar el siguiente pedido */
            proc_fondo_estado(slot_cons, PROC_LISTO);
        } else {
            c_pant++;
            c_estado = C_PEDIR;
            proc_fondo_estado(slot_cons, PROC_LISTO);
        }
        break;
    }
    }
    proc_fondo_sumar_tics(slot_cons, reloj_ticks() - t0);
}

/* ======================================================================
 *  Pantallas del Modo Fácil
 * ====================================================================== */
static void d_barra(const char *t, uint8_t color) {
    char v[81];
    for (int i = 0; i < COLS; i++) v[i] = ' ';
    v[COLS] = '\0';
    kvga_texto_en(0, 24, color, v);
    kvga_texto_en(1, 24, color, t);
}

/* Escribe s recortado a "ancho" letras visibles. Acepta texto en glifos
 * VGA (1 byte por letra) y letras UTF-8 del código fuente (2 bytes). */
static void d_texto(int x, int y, int ancho, uint8_t color, const char *s) {
    char t[100];
    int n = 0, vis = 0;
    for (int i = 0; s[i] && n < 97 && vis < ancho; i++, vis++) {
        uint8_t c = (uint8_t)s[i];
        t[n++] = s[i];
        if ((c == 0xC2 || c == 0xC3) && ((uint8_t)s[i + 1] & 0xC0) == 0x80) t[n++] = s[++i];
    }
    t[n] = '\0';
    kvga_texto_en(x, y, color, t);
}

static void d_barra_progreso(int x, int y, int ancho, int hecho, int total, uint8_t color) {
    int lleno = (total > 0) ? (hecho * ancho) / total : 0;
    if (lleno > ancho) lleno = ancho;
    for (int i = 0; i < ancho; i++) kvga_put_cell(x + i, y, i < lleno ? 0xDB : 0xB0, color);
}

/* Caja para escribir una dirección */
static int d_pedir_texto(const char *titulo, const char *etiqueta, char *buf, int max) {
    int len = d_len(buf);
    const int x0 = 6, y0 = 9, ancho = 68;
    while (1) {
        kvga_dibujar_caja(x0, y0, ancho, 8, kcol_caja(), kcol_borde());
        kvga_texto_en(x0 + 3, y0 + 1, kcol_caja_tit(), titulo);
        kvga_texto_en(x0 + 3, y0 + 3, kcol_caja(), etiqueta);
        int fx = x0 + 3 + d_len(etiqueta);
        int fw = x0 + ancho - 3 - fx;
        char vis[72];
        int ini = len >= fw ? len - fw + 1 : 0, k = 0;
        for (int i = 0; i < fw && k < 71; i++) vis[k++] = ' ';
        vis[k] = '\0';
        kvga_texto_en(fx, y0 + 3, 0x0F, vis);
        for (int i = ini, c = 0; i < len && c < fw; i++, c++) kvga_put_cell(fx + c, y0 + 3, (uint8_t)buf[i], 0x0F);
        kvga_texto_en(x0 + 3, y0 + 5, kcol_caja(), "Ejemplo: es.wikipedia.org/wiki/Guayaquil");
        kvga_texto_en(x0 + 3, y0 + 6, kcol_caja(), "Enter: agregar a la cola  |  ESC: cancelar");
        kset_cursor(fx + (len - ini), y0 + 3);
        int c = teclado_getkey();
        if (c == KEY_ESC) return 0;
        if (c == KEY_ENTER) { buf[len] = '\0'; return len > 0; }
        if (c == KEY_BS) { if (len > 0) buf[--len] = '\0'; }
        else if (c >= 32 && c < 0x100 && len < max - 1) { buf[len++] = (char)c; buf[len] = '\0'; }
    }
}

/* ¿La dirección termina en .pdf? */
static int parece_pdf(const char *s) {
    int n = d_len(s);
    if (n < 4) return 0;
    const char *e = s + n - 4;
    return e[0] == '.' && (e[1] | 32) == 'p' && (e[2] | 32) == 'd' && (e[3] | 32) == 'f';
}

static const char *nombre_estado(uint8_t e) {
    switch (e) {
        case PROC_NUEVO: return "Nuevo";
        case PROC_LISTO: return "Listo";
        case PROC_EJEC:  return "Ejecución";
        case PROC_BLOQ:  return "Bloqueado";
        case PROC_TERM:  return "Terminado";
        default:         return "-";
    }
}

/* ---------- "Ver por dentro": búfer, semáforos y procesos ---------- */
static void fila_semaforo(int y, const semaforo_t *s, const char *para_que) {
    char t[12];
    kvga_texto_en(4, y, kcol_dato(), s->nombre);
    int v = s->valor;
    char num[12];
    if (v < 0) { num[0] = '-'; d_num((uint32_t)(-v), num + 1); } else d_num((uint32_t)v, num);
    kvga_texto_en(13, y, v > 0 ? kcol_ok() : kcol_aviso(), num);
    d_num((uint32_t)s->n_espera, t);
    kvga_texto_en(20, y, s->n_espera ? kcol_aviso() : kcol_tenue(), t);
    d_num(s->total_wait, t);   kvga_texto_en(28, y, kcol_fondo(), t);
    d_num(s->total_signal, t); kvga_texto_en(36, y, kcol_fondo(), t);
    d_num(s->total_bloqueos, t); kvga_texto_en(45, y, kcol_fondo(), t);
    kvga_texto_en(54, y, kcol_tenue(), para_que);
}

static void dibujar_por_dentro(void) {
    kvga_barra_titulo("ARGOS - DESCARGAS POR DENTRO (PRODUCTOR-CONSUMIDOR)");
    kvga_limpiar_area(1, 23, kcol_fondo());

    /* Búfer circular de 6 lugares */
    kvga_texto_en(2, 2, kcol_titulo(), "Búfer circular (6 lugares)  -  Clase 17: productor-consumidor");
    int ocupados = en_bufer;
    for (int i = 0; i < DESC_N; i++) {
        int x = 4 + i * 12;
        /* un lugar está ocupado si está entre salida y entrada */
        int ocupado = 0;
        for (int k = 0; k < ocupados; k++) if ((salida + k) % DESC_N == i) ocupado = 1;
        uint8_t col = ocupado ? 0x2F : 0x80;
        kvga_texto_en(x, 4, col, ocupado ? "  pedido  " : "  (vacío) ");
        char n[4] = { '[', (char)('0' + i), ']', '\0' };
        kvga_texto_en(x + 3, 3, kcol_tenue(), n);
        if (i == entrada) kvga_texto_en(x, 5, kcol_acento(), "^ entrada");
        if (i == salida)  kvga_texto_en(x, 6, kcol_aviso(), "^ salida");
    }

    /* Semáforos */
    kvga_texto_en(2, 8, kcol_titulo(), "Semáforos");
    kvga_texto_en(4, 9, kcol_acento(), "Nombre   Valor  Cola    wait   signal  bloqueos Para qué");
    fila_semaforo(10, &vacios, "lugares libres");
    fila_semaforo(11, &llenos, "pedidos por bajar");
    fila_semaforo(12, &mutex,  "1 = búfer libre");

    /* Procesos */
    kvga_texto_en(2, 14, kcol_titulo(), "Procesos (Clase 13)");
    char t[64];
    d_cpy(t, "Productor : shell (PID 3)  -> ", sizeof(t));
    kvga_texto_en(4, 15, kcol_fondo(), t);
    uint8_t e_prod = proc_estado_slot(PROC_SLOT_SHELL);
    kvga_texto_en(34, 15, e_prod == PROC_BLOQ ? kcol_aviso() : kcol_ok(), nombre_estado(e_prod));
    d_cpy(t, "Consumidor: descargas (PID ", sizeof(t));
    d_cat_num(t, proc_pid_slot(slot_cons), sizeof(t));
    d_cat(t, ") -> ", sizeof(t));
    kvga_texto_en(4, 16, kcol_fondo(), t);
    uint8_t e_cons = proc_estado_slot(slot_cons);
    kvga_texto_en(4 + d_len(t), 16, e_cons == PROC_BLOQ ? kcol_aviso() : kcol_ok(), nombre_estado(e_cons));
    int xn = 4 + d_vis(t) + d_vis(nombre_estado(e_cons)) + 1;
    if (pausa_usuario)
        kvga_texto_en(xn, 16, kcol_aviso(), "(en pausa: tecla P)");
    else if (c_estado == C_BLOQ_LLENOS && sem_esperando(&llenos, slot_cons))
        kvga_texto_en(xn, 16, kcol_tenue(), "(dormido en wait(llenos): no gasta CPU)");
    else if (c_estado == C_ESPERANDO_RED)
        kvga_texto_en(xn, 16, kcol_tenue(), "(esperando la red: E/S)");
    if (e_prod == PROC_BLOQ)
        kvga_texto_en(45, 15, kcol_tenue(), "(dormido en wait(vacios))");

    /* Bitácora */
    kvga_texto_en(2, 18, kcol_titulo(), "Últimas operaciones");
    static char bit[SEM_BITACORA][64];
    int nb = sem_bitacora_leer(bit, SEM_BITACORA);
    int desde = nb > 5 ? nb - 5 : 0;
    for (int i = desde; i < nb; i++) d_texto(4, 19 + (i - desde), 74, kcol_dato(), bit[i]);

    d_barra("L: Llenar la cola (demostración) | P: Pausar/seguir | ESC: Volver", kcol_barra());
}

/* Ocho artículos de Wikipedia sobre temas de la materia: sirven para
 * llenar la cola y ver cómo el productor se bloquea en wait(vacios). */
static const char * const demo_urls[8] = {
    "es.wikipedia.org/wiki/Sistema_operativo",
    "es.wikipedia.org/wiki/Semáforo_(informática)",
    "es.wikipedia.org/wiki/Problema_productor-consumidor",
    "es.wikipedia.org/wiki/Proceso_(informática)",
    "es.wikipedia.org/wiki/Planificador",
    "es.wikipedia.org/wiki/Memoria_virtual",
    "es.wikipedia.org/wiki/Interrupción",
    "es.wikipedia.org/wiki/Paginación_de_memoria",
};

/* La dirección de los ejemplos está en UTF-8 (código fuente); el
 * productor espera texto en glifos VGA (como lo escribe el teclado). */
static void utf8_a_glifos(const char *src, char *dst, int max) {
    navegador_copiar_vga(dst, max, src, d_len(src));
}

static void pantalla_por_dentro(char *aviso) {
    uint32_t ult = 0;
    dibujar_mientras_espera = dibujar_por_dentro;
    dibujar_por_dentro();
    while (1) {
        int k = teclado_poll_key();
        if (!k) {
            if (reloj_ticks() - ult >= 25) { dibujar_por_dentro(); ult = reloj_ticks(); }
            reloj_hlt();
            continue;
        }
        if (k == KEY_ESC || k == 'q' || k == 'Q') break;
        if (k == 'p' || k == 'P') {
            pausa_usuario = !pausa_usuario;
            sem_bitacora_anotar("usuario", pausa_usuario ? "pausa el descargador" : "reanuda el descargador");
        } else if (k == 'l' || k == 'L') {
            /* El productor agrega 8 pedidos seguidos: caben 6 en el búfer
             * (más el que el consumidor ya tomó); el resto se bloquea. */
            for (int i = 0; i < 8; i++) {
                char url[120];
                utf8_a_glifos(demo_urls[i], url, sizeof(url));
                const char *err = 0;
                int r = descargas_encolar(DESC_WEB, 0, url, 0, &err);
                dibujar_por_dentro();
                if (r == 1) { d_cpy(aviso, "Demostración cancelada con Esc.", 76); break; }
                if (r < 0) { d_cpy(aviso, err ? err : "No se pudo agregar.", 76); break; }
                for (int w = 0; w < 30; w++) reloj_hlt();   /* 0,3 s para verlo */
            }
        }
        dibujar_por_dentro();
        ult = reloj_ticks();
    }
    dibujar_mientras_espera = 0;
}

/* ---------- Pantalla principal de Descargas ---------- */
static void dibujar_descargas(int sel, const char *aviso) {
    kvga_barra_titulo("ARGOS - DESCARGAS");
    kvga_limpiar_area(1, 23, kcol_fondo());

    /* Descargando ahora */
    kvga_texto_en(2, 2, kcol_titulo(), "Descargando ahora");
    if (descargas_trabajando()) {
        d_texto(4, 3, 72, kcol_dato(), actual.titulo);
        int total = c_pants > 0 ? c_pants : 1;
        d_barra_progreso(4, 4, 40, c_pant - 1, total, kcol_ok());
        char t[48] = "";
        d_cat(t, "pantalla ", sizeof(t));
        d_cat_num(t, (uint32_t)c_pant, sizeof(t));
        if (c_pants > 0) { d_cat(t, " de ", sizeof(t)); d_cat_num(t, (uint32_t)c_pants, sizeof(t)); }
        char kb[16];
        d_kb((uint32_t)c_len, kb);
        d_cat(t, " - ", sizeof(t));
        d_cat(t, kb, sizeof(t));
        kvga_texto_en(46, 4, kcol_fondo(), t);
        const char *m = pausa_usuario ? "En pausa (pulsa P para seguir)"
                      : (pausa_video ? "En pausa mientras ves YouTube" : c_motivo);
        kvga_texto_en(4, 5, pausa_usuario || pausa_video ? kcol_aviso() : kcol_tenue(), m);
    } else {
        kvga_texto_en(4, 3, kcol_tenue(), "Nada por ahora. Pulsa N para agregar una página o un PDF.");
        if (pausa_usuario) kvga_texto_en(4, 4, kcol_aviso(), "Descargador en pausa (pulsa P para seguir).");
    }

    /* En cola */
    int en_cola = descargas_en_cola();
    char t[48] = "En cola (";
    d_cat_num(t, (uint32_t)en_cola, sizeof(t));
    d_cat(t, " de 6 lugares)", sizeof(t));
    kvga_texto_en(2, 7, kcol_titulo(), t);
    if (en_cola == 0) kvga_texto_en(4, 8, kcol_tenue(), "La cola está vacía.");
    for (int k = 0; k < en_cola && k < 4; k++) {
        const pedido_t *p = &bufer[(salida + k) % DESC_N];
        char n[4] = { (char)('1' + k), '.', ' ', '\0' };
        kvga_texto_en(4, 8 + k, kcol_tenue(), n);
        kvga_texto_en(7, 8 + k, kcol_acento(), p->tipo == DESC_PDF ? "[PDF] " : "[WEB] ");
        d_texto(13, 8 + k, 64, kcol_fondo(), p->titulo);
    }
    if (en_cola > 4) kvga_texto_en(7, 12, kcol_tenue(), "... y más");

    /* Terminadas (la más nueva arriba) */
    kvga_texto_en(2, 13, kcol_titulo(), "Terminadas (Enter abre el archivo)");
    if (n_hechas == 0) kvga_texto_en(4, 14, kcol_tenue(), "Todavía no terminó ninguna.");
    for (int r = 0; r < n_hechas && r < 8; r++) {
        const hecho_t *h = &hechas[n_hechas - 1 - r];
        int y = 14 + r;
        int es = (r == sel);
        uint8_t col = es ? kcol_sel() : kcol_fondo();
        char v[77];
        for (int c = 0; c < 76; c++) v[c] = ' ';
        v[76] = '\0';
        kvga_texto_en(2, y, col, v);
        kvga_put_cell(3, y, h->ok ? 0xFB : 'x', es ? col : (h->ok ? kcol_ok() : kcol_aviso()));   /* √ o x */
        if (h->ok) {
            kvga_texto_en(5, y, es ? col : kcol_dato(), h->archivo);
            kvga_texto_en(39, y, es ? col : kcol_tenue(), h->nota);
        } else {
            d_texto(5, y, 32, es ? col : kcol_dato(), h->titulo);
            d_texto(39, y, 38, es ? col : kcol_aviso(), h->nota);
        }
    }

    kvga_texto_en(2, 22, kcol_tenue(), "Puedes salir de esta pantalla: la descarga sigue mientras usas ArgosOS.");
    if (aviso && aviso[0]) d_barra(aviso, 0x1E);
    else d_barra("N: Nueva | Enter: Abrir | P: Pausar/seguir | I: Ver por dentro | ESC: Volver", kcol_barra());
    kset_cursor(2, n_hechas ? 14 + sel : 24);
}

void descargas_pantalla(void) {
    if (!iniciado) descargas_init();
    int sel = 0;
    char aviso[80] = "";
    uint32_t ult = 0;
    int n_hechas_antes = n_hechas;
    dibujar_descargas(sel, aviso);
    while (1) {
        int k = teclado_poll_key();
        if (!k) {
            /* Refrescar 4 veces por segundo para ver avanzar la barra */
            if (reloj_ticks() - ult >= 25) {
                if (n_hechas != n_hechas_antes) { sel = 0; n_hechas_antes = n_hechas; }
                dibujar_descargas(sel, aviso);
                ult = reloj_ticks();
            }
            reloj_hlt();
            continue;
        }
        aviso[0] = '\0';
        if (k == KEY_ESC || k == 'q' || k == 'Q') break;
        else if (k == KEY_UP && n_hechas) sel = (sel + n_hechas - 1) % (n_hechas < 8 ? n_hechas : 8);
        else if (k == KEY_DOWN && n_hechas) sel = (sel + 1) % (n_hechas < 8 ? n_hechas : 8);
        else if (k == 'p' || k == 'P') {
            pausa_usuario = !pausa_usuario;
            sem_bitacora_anotar("usuario", pausa_usuario ? "pausa el descargador" : "reanuda el descargador");
            d_cpy(aviso, pausa_usuario ? "Descargador en pausa." : "Descargador en marcha.", sizeof(aviso));
        } else if (k == 'i' || k == 'I') {
            pantalla_por_dentro(aviso);
        } else if (k == 'n' || k == 'N') {
            char dir[200] = "";
            if (d_pedir_texto("Nueva descarga (página web o PDF)", "Dirección: ", dir, 190)) {
                const char *err = 0;
                dibujar_mientras_espera = 0;
                int r = descargas_encolar(parece_pdf(dir) ? DESC_PDF : DESC_WEB, 0, dir, 0, &err);
                if (r == 0) d_cpy(aviso, "Agregada a la cola. Puedes seguir usando ArgosOS.", sizeof(aviso));
                else if (r == 1) d_cpy(aviso, "Cancelado.", sizeof(aviso));
                else d_cpy(aviso, err ? err : "No se pudo agregar.", sizeof(aviso));
            }
        } else if (k == KEY_ENTER && n_hechas) {
            const hecho_t *h = &hechas[n_hechas - 1 - sel];
            if (!h->ok) { d_cpy(aviso, "Esa descarga falló: vuelve a agregarla con N.", sizeof(aviso)); }
            else {
                int16_t dir = fs_dir_raiz("Descargas", 0, 0);
                int16_t antes = fs_dir_actual_id();
                if (dir < 0 || fs_ir_a_dir(dir) != 0) d_cpy(aviso, "No existe la carpeta /Descargas.", sizeof(aviso));
                else {
                    if (fs_edit(h->archivo) != 0) d_cpy(aviso, "Ese archivo ya no está en /Descargas.", sizeof(aviso));
                    fs_ir_a_dir(antes);           /* volver a la carpeta donde estaba */
                }
            }
        }
        dibujar_descargas(sel, aviso);
        ult = reloj_ticks();
    }
    kclear();
}

/* ======================================================================
 *  Consola
 * ====================================================================== */
static int d_igual(const char *a, const char *b) {
    while (*a && *a == *b) { a++; b++; }
    return *a == *b;
}

static void imprimir_sem(const semaforo_t *s) {
    kset_color(0x0F); kprint("  "); kprint(s->nombre);
    for (int i = d_len(s->nombre); i < 8; i++) kputc(' ');
    kset_color(0x07); kprint("valor = ");
    if (s->valor < 0) { kputc('-'); kprint_dec((uint32_t)(-s->valor)); } else kprint_dec((uint32_t)s->valor);
    kprint("   en cola = "); kprint_dec((uint32_t)s->n_espera);
    kprint("   wait = "); kprint_dec(s->total_wait);
    kprint("   signal = "); kprint_dec(s->total_signal);
    kprint("\n");
}

void descargas_cmd(const char *args) {
    if (!iniciado) descargas_init();
    while (*args == ' ') args++;
    if (d_igual(args, "ver")) { descargas_pantalla(); return; }
    if (d_igual(args, "pausa")) { pausa_usuario = 1; kprint("Descargador en pausa.\n"); return; }
    if (d_igual(args, "seguir")) { pausa_usuario = 0; kprint("Descargador en marcha.\n"); return; }
    if (d_igual(args, "limpiar")) { n_hechas = 0; kprint("Lista de terminadas borrada.\n"); return; }
    if (d_igual(args, "sem")) {
        kset_color(0x0D); kprint("=== Cola de descargas: semáforos (Clase 17) ===\n");
        imprimir_sem(&vacios);
        imprimir_sem(&llenos);
        imprimir_sem(&mutex);
        kset_color(0x0B); kprint("  entrada = "); kprint_dec((uint32_t)entrada);
        kprint("  salida = "); kprint_dec((uint32_t)salida); kprint("  (búfer circular de 6)\n");
        kprint("  Productor: shell (PID 3) "); kprint(nombre_estado(proc_estado_slot(PROC_SLOT_SHELL)));
        kprint(" | Consumidor: descargas (PID "); kprint_dec(proc_pid_slot(slot_cons)); kprint(") ");
        kprint(nombre_estado(proc_estado_slot(slot_cons))); kprint("\n");
        static char bit[SEM_BITACORA][64];
        int nb = sem_bitacora_leer(bit, SEM_BITACORA);
        kset_color(0x08);
        for (int i = 0; i < nb; i++) { kprint("  "); kprint(bit[i]); kprint("\n"); }
        kset_color(0x07);
        return;
    }
    if (args[0]) {
        kprint("Uso: descargas [ver | sem | pausa | seguir | limpiar]\n");
        kprint("     descargar <dirección>   (agrega una página o PDF a la cola)\n");
        return;
    }
    kset_color(0x0D); kprint("=== Cola de descargas ===\n");
    kset_color(0x0B); kprint("Ahora: "); kset_color(0x0F);
    if (descargas_trabajando()) {
        kprint(actual.titulo); kprint(" (pantalla "); kprint_dec((uint32_t)c_pant);
        if (c_pants) { kprint(" de "); kprint_dec((uint32_t)c_pants); }
        kprint(")\n");
    } else kprint(pausa_usuario ? "nada (en pausa)\n" : "nada\n");
    kset_color(0x0B); kprint("En cola: "); kset_color(0x0F); kprint_dec((uint32_t)descargas_en_cola()); kprint(" de 6\n");
    for (int k = 0; k < descargas_en_cola(); k++) {
        kset_color(0x07); kprint("  "); kprint_dec((uint32_t)(k + 1)); kprint(". ");
        kprint(bufer[(salida + k) % DESC_N].titulo); kprint("\n");
    }
    kset_color(0x0B); kprint("Terminadas: "); kset_color(0x0F);
    kprint_dec(total_ok); kprint(" bien, "); kprint_dec(total_fallas); kprint(" con error\n");
    for (int r = 0; r < n_hechas; r++) {
        const hecho_t *h = &hechas[n_hechas - 1 - r];
        kset_color(h->ok ? 0x0A : 0x0C);
        kprint(h->ok ? "  OK  /Descargas/" : "  ERR ");
        kprint(h->ok ? h->archivo : h->titulo);
        kset_color(0x08); kprint("  "); kprint(h->nota); kprint("\n");
    }
    kset_color(0x07);
}

void descargar_cmd(const char *args) {
    while (*args == ' ') args++;
    if (!*args) {
        kprint("Uso: descargar <dirección>   (ej: descargar es.wikipedia.org/wiki/Guayaquil)\n");
        kprint("La página se baja en segundo plano a /Descargas. Mira el avance con 'descargas'.\n");
        return;
    }
    const char *err = 0;
    int r = descargas_encolar(parece_pdf(args) ? DESC_PDF : DESC_WEB, 0, args, 0, &err);
    if (r == 0) {
        kset_color(0x0A); kprint("En cola. "); kset_color(0x07);
        kprint("Sigue trabajando; avisará arriba cuando termine ('descargas' para ver).\n");
    } else if (r == 1) {
        kprint("\nCancelado.\n");
    } else {
        kset_color(0x0C); kprint(err ? err : "No se pudo agregar."); kprint("\n"); kset_color(0x07);
    }
}
