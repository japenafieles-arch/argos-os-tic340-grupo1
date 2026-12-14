/*
 * Mejora 5 (Clase 17: comunicación entre procesos, pipes).
 *
 * Tubería "|" en la consola de ARGOS:
 *
 *     ls | buscar txt | contar
 *
 * En Linux, un pipe es un buffer del kernel: el primer proceso ESCRIBE en
 * él y el segundo LEE de él. Aquí no hay procesos separados, así que se
 * hace de forma secuencial con la misma idea:
 *
 *   1) Se ejecuta el primer comando con la salida "capturada": todo lo que
 *      imprimiría en pantalla (kputc) se guarda en un buffer en memoria.
 *   2) Cada filtro siguiente lee ese buffer como su entrada y escribe su
 *      resultado en otro buffer.
 *   3) El último resultado se muestra en pantalla.
 *
 * Filtros disponibles (solo funcionan después de un "|"):
 *   buscar <texto>      deja solo las líneas que contienen el texto (grep)
 *   contar              cuenta líneas, palabras y caracteres         (wc)
 *   primeras [n]        primeras n líneas (por defecto 10)          (head)
 *   ultimas [n]         últimas n líneas (por defecto 10)           (tail)
 *   ordenar             ordena las líneas alfabéticamente           (sort)
 *   guardar <archivo>   guarda el resultado en un archivo           (> archivo)
 *   agregar <archivo>   lo añade al final del archivo              (>> archivo)
 *                       (Mejora 6: los archivos ya pueden pasar de 4 KB)
 */
#include <stdint.h>
#include "tuberia.h"
#include "fs.h"

extern void kputc(char c);
extern void kprint(const char *s);
extern void kprint_dec(uint32_t v);
extern void kset_color(uint8_t c);

#define TUB_MAX      16384  /* capacidad de cada buffer (Mejora 6: antes 4 KB) */
#define TUB_ETAPAS   6      /* máximo de comandos unidos con "|" */
#define TUB_LINEAS   200    /* máximo de líneas que puede ordenar "ordenar" */

/* Dos buffers que se turnan: uno es la entrada del filtro y otro su salida. */
static char buf_a[TUB_MAX];
static char buf_b[TUB_MAX];
static char *tub_entrada = buf_a;
static char *tub_salida  = buf_b;
static int  tub_len = 0;               /* bytes en el buffer que se captura */
static int  capturando = 0;            /* 1 = kputc escribe en el buffer   */
static int  desbordado = 0;            /* 1 = se llenó el buffer           */

/* ---------- Captura de la salida (la llama kputc) ---------- */

int tuberia_capturando(void) {
    return capturando;
}

void tuberia_putc(char c) {
    if (c == '\b') {                   /* retroceso: borrar el último */
        if (tub_len > 0) tub_len--;
        return;
    }
    if (tub_len < TUB_MAX - 1) tub_salida[tub_len++] = c;
    else desbordado = 1;
}

/* ---------- Utilidades de texto ---------- */

static int t_largo(const char *s) { int n = 0; while (s[n]) n++; return n; }

static char t_minus(char c) {
    if (c >= 'A' && c <= 'Z') return (char)(c + 32);
    return c;
}

/* Compara dos líneas (para ordenar). Devuelve <0, 0 o >0. */
static int t_cmp_linea(const char *a, int la, const char *b, int lb) {
    int n = la < lb ? la : lb;
    for (int i = 0; i < n; i++) {
        char x = t_minus(a[i]), y = t_minus(b[i]);
        if (x != y) return (unsigned char)x - (unsigned char)y;
    }
    return la - lb;
}

/* ¿La línea [ini, ini+len) contiene el patrón? (sin distinguir mayúsculas) */
static int t_contiene(const char *linea, int len, const char *pat) {
    int lp = t_largo(pat);
    if (lp == 0) return 1;
    for (int i = 0; i + lp <= len; i++) {
        int j = 0;
        while (j < lp && t_minus(linea[i + j]) == t_minus(pat[j])) j++;
        if (j == lp) return 1;
    }
    return 0;
}

static int t_numero(const char *s, int defecto) {
    while (*s == ' ') s++;
    if (*s < '0' || *s > '9') return defecto;
    int v = 0;
    while (*s >= '0' && *s <= '9') { v = v * 10 + (*s - '0'); s++; }
    return v;
}

/* Añade texto al buffer de salida. */
static void sal_agregar(const char *s, int n) {
    for (int i = 0; i < n; i++) {
        if (tub_len < TUB_MAX - 1) tub_salida[tub_len++] = s[i];
        else { desbordado = 1; return; }
    }
}

static void sal_numero(uint32_t v) {
    char b[11]; int n = 0;
    do { b[n++] = (char)('0' + v % 10); v /= 10; } while (v);
    while (n--) sal_agregar(&b[n], 1);
}

/* ---------- Filtros: leen "entrada" (len bytes) y escriben en la salida ---------- */

static void filtro_buscar(const char *in, int len, const char *patron) {
    int ini = 0;
    while (ini < len) {
        int fin = ini;
        while (fin < len && in[fin] != '\n') fin++;
        if (t_contiene(in + ini, fin - ini, patron)) {
            sal_agregar(in + ini, fin - ini);
            sal_agregar("\n", 1);
        }
        ini = fin + 1;
    }
}

static void filtro_contar(const char *in, int len) {
    uint32_t lineas = 0, palabras = 0;
    int en_palabra = 0;
    for (int i = 0; i < len; i++) {
        if (in[i] == '\n') lineas++;
        if (in[i] == ' ' || in[i] == '\n' || in[i] == '\t') en_palabra = 0;
        else if (!en_palabra) { en_palabra = 1; palabras++; }
    }
    if (len > 0 && in[len - 1] != '\n') lineas++;   /* última línea sin \n */
    sal_agregar("Líneas: ", 9);     sal_numero(lineas);
    sal_agregar("  Palabras: ", 12); sal_numero(palabras);
    sal_agregar("  Caracteres: ", 14); sal_numero((uint32_t)len);
    sal_agregar("\n", 1);
}

static void filtro_primeras(const char *in, int len, int n) {
    int i = 0, lineas = 0;
    while (i < len && lineas < n) {
        sal_agregar(&in[i], 1);
        if (in[i] == '\n') lineas++;
        i++;
    }
}

static void filtro_ultimas(const char *in, int len, int n) {
    /* Se recorre desde el final contando saltos de línea. */
    int fin = len;
    if (fin > 0 && in[fin - 1] == '\n') fin--;      /* ignorar el \n final */
    int i = fin, lineas = 0;
    while (i > 0) {
        if (in[i - 1] == '\n') { lineas++; if (lineas == n) break; }
        i--;
    }
    sal_agregar(in + i, len - i);
}

static void filtro_ordenar(const char *in, int len) {
    int ini[TUB_LINEAS], lon[TUB_LINEAS];
    int n = 0, p = 0;
    while (p < len && n < TUB_LINEAS) {
        int f = p;
        while (f < len && in[f] != '\n') f++;
        ini[n] = p; lon[n] = f - p; n++;
        p = f + 1;
    }
    /* Ordenamiento por inserción: sencillo y suficiente para pocas líneas. */
    for (int i = 1; i < n; i++) {
        int ki = ini[i], kl = lon[i], j = i - 1;
        while (j >= 0 && t_cmp_linea(in + ini[j], lon[j], in + ki, kl) > 0) {
            ini[j + 1] = ini[j]; lon[j + 1] = lon[j]; j--;
        }
        ini[j + 1] = ki; lon[j + 1] = kl;
    }
    for (int i = 0; i < n; i++) {
        sal_agregar(in + ini[i], lon[i]);
        sal_agregar("\n", 1);
    }
}

/* Guarda la entrada en un archivo. No deja nada en la salida salvo un aviso. */
static void filtro_guardar(const char *in, int len, const char *nombre, int al_final) {
    static char contenido[MAX_ARCHIVO];
    int previo = 0;
    if (al_final) {                     /* agregar: primero lo que ya tenía */
        previo = fs_leer_archivo_buf(nombre, contenido, MAX_ARCHIVO);
        if (previo < 0) previo = 0;
    }
    int n = len < MAX_ARCHIVO - 1 - previo ? len : MAX_ARCHIVO - 1 - previo;
    for (int i = 0; i < n; i++) contenido[previo + i] = in[i];
    contenido[previo + n] = '\0';
    n += previo;
    const char *err = 0;
    if (fs_guardar_silencioso(nombre, contenido, &err) == 0) {
        sal_agregar("Resultado guardado en '", 23);
        sal_agregar(nombre, t_largo(nombre));
        sal_agregar("' (", 3); sal_numero((uint32_t)n); sal_agregar(" bytes).\n", 9);
    } else {
        sal_agregar("Error al guardar: ", 18);
        sal_agregar(err ? err : "desconocido", t_largo(err ? err : "desconocido"));
        sal_agregar("\n", 1);
    }
}

/* ---------- Separar una etapa en nombre + argumento ---------- */

static int t_igual(const char *a, const char *b) {
    while (*a && *a == *b) { a++; b++; }
    return *a == *b;
}

/* Aplica el filtro "etapa" a la entrada. Devuelve 0 si existe, -1 si no. */
static int aplicar_filtro(char *etapa, const char *in, int len) {
    while (*etapa == ' ') etapa++;
    char *arg = etapa;
    while (*arg && *arg != ' ') arg++;
    if (*arg) *arg++ = '\0';
    while (*arg == ' ') arg++;

    if (t_igual(etapa, "buscar") || t_igual(etapa, "grep"))        filtro_buscar(in, len, arg);
    else if (t_igual(etapa, "contar") || t_igual(etapa, "wc"))     filtro_contar(in, len);
    else if (t_igual(etapa, "primeras") || t_igual(etapa, "head")) filtro_primeras(in, len, t_numero(arg, 10));
    else if (t_igual(etapa, "ultimas") || t_igual(etapa, "tail"))  filtro_ultimas(in, len, t_numero(arg, 10));
    else if (t_igual(etapa, "ordenar") || t_igual(etapa, "sort"))  filtro_ordenar(in, len);
    else if (t_igual(etapa, "guardar")) {
        if (!*arg) { sal_agregar("Uso: ... | guardar <archivo>\n", 30); return 0; }
        filtro_guardar(in, len, arg, 0);
    }
    else if (t_igual(etapa, "agregar")) {
        if (!*arg) { sal_agregar("Uso: ... | agregar <archivo>\n", 30); return 0; }
        filtro_guardar(in, len, arg, 1);
    }
    else {
        kset_color(0x0C);
        kprint("Error: '"); kprint(etapa); kprint("' no es un filtro.\n");
        kset_color(0x07);
        kprint("Filtros: buscar <txt>, contar, primeras [n], ultimas [n], ordenar, guardar/agregar <arch>\n");
        return -1;
    }
    return 0;
}

/* Muestra un buffer. Los textos de los filtros vienen en UTF-8 (á = C3 A1):
 * esos pares pasan por kprint, que los convierte al juego de caracteres VGA. */
static void mostrar(const char *s, int n) {
    for (int i = 0; i < n; i++) {
        uint8_t c = (uint8_t)s[i];
        if ((c == 0xC3 || c == 0xC2) && i + 1 < n && ((uint8_t)s[i + 1] & 0xC0) == 0x80) {
            char par[3] = { s[i], s[i + 1], '\0' };
            kprint(par);
            i++;
        } else {
            kputc((char)c);
        }
    }
}

/* ---------- Punto de entrada desde la consola ---------- */

int tuberia_hay(const char *linea) {
    for (int i = 0; linea[i]; i++) if (linea[i] == '|') return 1;
    return 0;
}

void tuberia_ejecutar(const char *linea_in, void (*ejecutar)(const char *)) {
    /* Copia de la línea partida en etapas por cada "|". */
    static char linea[128];
    char *etapas[TUB_ETAPAS];
    int n = 0, i = 0;
    while (linea_in[i] && i < 127) { linea[i] = linea_in[i]; i++; }
    linea[i] = '\0';

    etapas[n++] = linea;
    for (char *p = linea; *p; p++) {
        if (*p == '|') {
            *p = '\0';
            if (n == TUB_ETAPAS) { kprint("Error: máximo 5 '|' en una línea.\n"); return; }
            etapas[n++] = p + 1;
        }
    }
    for (int k = 0; k < n; k++) {
        char *e = etapas[k];
        int largo = t_largo(e);                      /* quitar espacios finales */
        while (largo > 0 && e[largo - 1] == ' ') e[--largo] = '\0';
        while (*e == ' ') e++;
        if (!*e) { kprint("Uso: comando | filtro   (ej: ls | buscar txt)\n"); return; }
    }

    /* 1) Primer comando con la salida capturada en el buffer. */
    tub_salida = buf_a;
    tub_len = 0;
    desbordado = 0;
    capturando = 1;
    ejecutar(etapas[0]);
    capturando = 0;

    /* 2) Cada filtro: la salida anterior pasa a ser su entrada. */
    for (int k = 1; k < n; k++) {
        tub_entrada = tub_salida;
        int len_entrada = tub_len;
        tub_salida = (tub_entrada == buf_a) ? buf_b : buf_a;
        tub_len = 0;
        if (aplicar_filtro(etapas[k], tub_entrada, len_entrada) != 0) return;
    }

    /* 3) Mostrar el resultado final en pantalla. */
    mostrar(tub_salida, tub_len);
    if (tub_len > 0 && tub_salida[tub_len - 1] != '\n') kputc('\n');
    if (desbordado) {
        kset_color(0x0E);
        kprint("(aviso: la salida pasó de 16 KB y se recortó)\n");
        kset_color(0x07);
    }
}
