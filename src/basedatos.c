/*
 * Mejora 7 (Clase 19: introducción a los sistemas de gestión de bases de datos)
 *
 * Mini base de datos de ArgosOS. En clase: "un archivo guarda datos; un
 * SGBD los administra". Aquí el SGBD es este módulo: el usuario (o el
 * programa) solo dice QUÉ quiere y este código decide CÓMO leer y escribir
 * el archivo de la tabla en TIC340FS.
 *
 *   Comando de ArgosOS                         SQL equivalente
 *   bd crear notas nombre nota:numero          CREATE TABLE notas (...)
 *   bd insertar notas Ana 9                    INSERT INTO notas VALUES (...)
 *   bd buscar notas nota>7 ordenar nota desc   SELECT * FROM notas WHERE nota > 7
 *                                              ORDER BY nota DESC
 *   bd cambiar notas 3 nota=10                 UPDATE notas SET nota = 10 WHERE id = 3
 *   bd borrar notas id=3                       DELETE FROM notas WHERE id = 3
 *   bd resumen notas nota por materia          SELECT materia, COUNT(*), AVG(nota) ...
 *                                              GROUP BY materia
 *
 * Ideas de la clase que se ven aquí:
 *   - Tabla = filas (registros) y columnas (campos). Cada columna tiene un
 *     TIPO: texto o numero.
 *   - Clave primaria (PK): la columna "id" la pone el SGBD solo, no se
 *     repite y nunca está vacía.
 *   - Integridad: se rechazan datos que rompen las reglas (letras en una
 *     columna numero, el separador '|', columnas de más o de menos).
 *   - Atomicidad: cada cambio arma la tabla completa en memoria y la
 *     escribe de una sola vez. Si algo falla, el archivo queda como estaba.
 *
 * Cada tabla es un archivo de texto en /bd (se puede ver con cat):
 *   # Tabla de ArgosOS (Mejora 7). No cambies las 3 primeras líneas.
 *   id:numero|nombre:texto|materia:texto|nota:numero
 *   siguiente=4
 *   1|Ana|Matemática|9
 *   2|Luis|Lengua|8.5
 */
#include <stdint.h>
#include "basedatos.h"
#include "multitarea.h"
#include "fs.h"
#include "teclado.h"
#include "audit.h"

extern void kprint(const char *s);
extern void kputc(char c);
extern void kset_color(uint8_t c);
extern void kprint_dec(uint32_t v);
extern void kvga_texto_en(int x, int y, uint8_t color, const char *s);
extern void kvga_dibujar_caja(int x0, int y0, int ancho, int alto, uint8_t fondo, uint8_t borde);
extern void kvga_barra_titulo(const char *t);
extern void kvga_limpiar_area(int y_ini, int y_fin, uint8_t color);
extern void kset_cursor(int x, int y);
extern const char *kernel_usuario_corto(void);
extern uint8_t kcol_fondo(void);
extern uint8_t kcol_barra(void);
extern uint8_t kcol_caja(void);
extern uint8_t kcol_borde(void);
extern uint8_t kcol_caja_tit(void);
extern uint8_t kcol_sel(void);
extern uint8_t kcol_acento(void);
extern uint8_t kcol_ok(void);
extern uint8_t kcol_aviso(void);
extern uint8_t kcol_tenue(void);
extern uint8_t kcol_dato(void);

#define BD_CARPETA    "bd"
#define BD_EXT        ".tabla"
#define BD_MAX_COLS   8          /* id + 7 columnas del usuario */
#define BD_MAX_FILAS  500
#define BD_MAX_CELDA  31         /* caracteres por dato */
#define BD_MAX_NOMBRE 15         /* caracteres por nombre de tabla o columna */
#define BD_POOL       4096       /* datos nuevos o cambiados en esta operación */

enum { T_TEXTO = 0, T_NUMERO = 1 };

typedef struct {
    char    nombre[BD_MAX_NOMBRE + 1];
    uint8_t tipo;
} bd_col_t;

/* La tabla que está "abierta": se lee del archivo, se cambia y se guarda */
typedef struct {
    char      nombre[BD_MAX_NOMBRE + 1];
    int       ncols;
    bd_col_t  col[BD_MAX_COLS];                     /* col[0] es "id" */
    int       nfilas;
    char     *celda[BD_MAX_FILAS][BD_MAX_COLS];     /* apuntan a texto[] o pool[] */
    uint32_t  siguiente;                            /* próximo id (clave primaria) */
} bd_tabla_t;

/* Mejora 17: el servidor web puede publicar una tabla mientras el usuario
 * tiene otra abierta. Cada uno usa su propia copia; "tp" y "texto" dicen
 * cuál es la actual (bd_a_html las cambia y las deja como estaban). */
static bd_tabla_t t_usuario, t_web;
static bd_tabla_t *tp = &t_usuario;
#define T (*tp)
static char texto_usuario[MAX_ARCHIVO];      /* el archivo de la tabla, partido en celdas */
static char texto_web[MAX_ARCHIVO];
static char *texto = texto_usuario;
static char salida[MAX_ARCHIVO];     /* la tabla armada para guardarla */
static char pool[BD_POOL];
static int  pool_len = 0;
static char vacio[1] = "";

/* ======================================================================
 *  Utilidades de texto
 * ====================================================================== */
static int b_len(const char *s) { int n = 0; while (s[n]) n++; return n; }

static void b_cpy(char *d, const char *s, int max) {
    int i = 0;
    while (s[i] && i < max - 1) { d[i] = s[i]; i++; }
    d[i] = '\0';
}

static char b_min(char c) {
    uint8_t u = (uint8_t)c;
    if (u >= 'A' && u <= 'Z') return (char)(u + 32);
    if (u == 0xA5) return (char)0xA4;   /* Ñ -> ñ (código VGA) */
    if (u == 0x90) return (char)0x82;   /* É -> é */
    return c;
}

static int b_igual(const char *a, const char *b) {
    while (*a && *b) { if (*a++ != *b++) return 0; }
    return *a == *b;
}

static int b_igual_ci(const char *a, const char *b) {
    while (*a && *b) { if (b_min(*a++) != b_min(*b++)) return 0; }
    return *a == *b;
}

static int b_cmp_ci(const char *a, const char *b) {
    while (*a && b_min(*a) == b_min(*b)) { a++; b++; }
    return (int)(uint8_t)b_min(*a) - (int)(uint8_t)b_min(*b);
}

static int b_contiene_ci(const char *t, const char *p) {
    if (!*p) return 1;
    for (int i = 0; t[i]; i++) {
        int j = 0;
        while (p[j] && t[i + j] && b_min(t[i + j]) == b_min(p[j])) j++;
        if (!p[j]) return 1;
    }
    return 0;
}

static void u32_txt(uint32_t v, char *out) {
    char tmp[12];
    int n = 0;
    do { tmp[n++] = (char)('0' + v % 10); v /= 10; } while (v);
    for (int i = 0; i < n; i++) out[i] = tmp[n - 1 - i];
    out[n] = '\0';
}

/* Número con 2 decimales guardado como entero x100 (sin coma flotante):
 * "8.5" -> 850, "-3" -> -300. Acepta punto o coma decimal. */
static int num_leer(const char *s, int32_t *out) {
    int neg = 0, i = 0, dig = 0;
    int32_t ent = 0, dec = 0;
    if (s[i] == '-') { neg = 1; i++; }
    while (s[i] >= '0' && s[i] <= '9') {
        if (++dig > 7) return 0;                        /* hasta 9.999.999 */
        ent = ent * 10 + (s[i++] - '0');
    }
    if (dig == 0) return 0;
    if (s[i] == '.' || s[i] == ',') {
        i++;
        int nd = 0;
        while (s[i] >= '0' && s[i] <= '9') {
            if (++nd > 2) return 0;                     /* máximo 2 decimales */
            dec = dec * 10 + (s[i++] - '0');
        }
        if (nd == 0) return 0;
        if (nd == 1) dec *= 10;
    }
    if (s[i] != '\0') return 0;
    int32_t v = ent * 100 + dec;
    *out = neg ? -v : v;
    return 1;
}

/* Escribe un número x100 como texto: 850 -> "8.50", 900 -> "9" */
static void num_txt(int32_t v, char *out) {
    int p = 0;
    if (v < 0) { out[p++] = '-'; v = -v; }
    u32_txt((uint32_t)(v / 100), out + p);
    p = b_len(out);
    int32_t d = v % 100;
    if (d) {
        out[p++] = '.';
        out[p++] = (char)('0' + d / 10);
        if (d % 10) out[p++] = (char)('0' + d % 10);
    }
    out[p] = '\0';
}

static int nombre_ok(const char *s) {
    int n = b_len(s);
    if (n == 0 || n > BD_MAX_NOMBRE) return 0;
    for (int i = 0; i < n; i++) {
        char c = s[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_'))
            return 0;
    }
    return 1;
}

static void archivo_de(const char *tabla, char *out) {
    b_cpy(out, tabla, 20);
    int n = b_len(out);
    b_cpy(out + n, BD_EXT, 8);
}

/* ======================================================================
 *  El "motor": leer, validar, cambiar y guardar una tabla
 * ====================================================================== */

/* Lee /bd/<tabla>.tabla y la parte en filas y celdas. Devuelve 0 o un error. */
static const char *bd_cargar(const char *tabla) {
    pool_len = 0;
    T.ncols = 0;
    T.nfilas = 0;
    if (!nombre_ok(tabla)) return "Nombre de tabla no válido (letras, números y _, hasta 15)";
    int16_t dir = fs_dir_raiz(BD_CARPETA, 0, 0);
    if (dir < 0) return "Todavía no hay tablas (usa: bd crear o bd ejemplo)";
    char arch[MAX_NOMBRE];
    archivo_de(tabla, arch);
    int n = fs_leer_en_dir(dir, arch, texto, MAX_ARCHIVO);
    if (n == -2) return "La tabla no tiene permiso de lectura";
    if (n < 0) return "No existe esa tabla (mira las que hay con: bd tablas)";
    b_cpy(T.nombre, tabla, sizeof(T.nombre));

    char *p = texto;
    /* línea 1: comentario */
    if (*p != '#') return "El archivo no es una tabla de ArgosOS";
    while (*p && *p != '\n') p++;
    if (*p) p++;
    /* línea 2: columnas "nombre:tipo|nombre:tipo" */
    char *ini = p;
    while (*p && *p != '\n') p++;
    if (*p) *p++ = '\0';
    while (*ini && T.ncols < BD_MAX_COLS) {
        char *c = ini;
        while (*ini && *ini != '|') ini++;
        if (*ini) *ini++ = '\0';
        char *dos = c;
        while (*dos && *dos != ':') dos++;
        uint8_t tipo = T_TEXTO;
        if (*dos) { *dos++ = '\0'; if (dos[0] == 'n') tipo = T_NUMERO; }
        b_cpy(T.col[T.ncols].nombre, c, BD_MAX_NOMBRE + 1);
        T.col[T.ncols].tipo = tipo;
        T.ncols++;
    }
    if (T.ncols < 2 || !b_igual(T.col[0].nombre, "id")) return "El archivo de la tabla está dañado (columnas)";
    /* línea 3: siguiente=N */
    T.siguiente = 1;
    if (p[0] == 's') {
        while (*p && *p != '=') p++;
        if (*p) p++;
        uint32_t v = 0;
        while (*p >= '0' && *p <= '9') v = v * 10 + (uint32_t)(*p++ - '0');
        T.siguiente = v ? v : 1;
        while (*p && *p != '\n') p++;
        if (*p) p++;
    }
    /* filas */
    while (*p && T.nfilas < BD_MAX_FILAS) {
        char *lin = p;
        while (*p && *p != '\n') p++;
        if (*p) *p++ = '\0';
        if (!lin[0] || lin[0] == '\r') continue;
        int c = 0;
        while (c < T.ncols) {
            T.celda[T.nfilas][c++] = lin;
            while (*lin && *lin != '|') lin++;
            if (*lin) *lin++ = '\0';
            else break;
        }
        while (c < T.ncols) T.celda[T.nfilas][c++] = vacio;    /* faltaban datos */
        T.nfilas++;
    }
    return 0;
}

/* Arma el archivo completo y lo guarda de una vez (todo o nada) */
static const char *bd_guardar(void) {
    int n = 0;
    const int max = (int)sizeof(salida) - 1;
#define PONER(s) do { const char *_s = (s); while (*_s) { if (n >= max) return "La tabla llegó al máximo de 32 KB"; salida[n++] = *_s++; } } while (0)
    PONER("# Tabla de ArgosOS (Mejora 7). No cambies las 3 primeras líneas.\n");
    for (int c = 0; c < T.ncols; c++) {
        if (c) PONER("|");
        PONER(T.col[c].nombre);
        PONER(T.col[c].tipo == T_NUMERO ? ":numero" : ":texto");
    }
    char num[12];
    u32_txt(T.siguiente, num);
    PONER("\nsiguiente="); PONER(num); PONER("\n");
    for (int f = 0; f < T.nfilas; f++) {
        for (int c = 0; c < T.ncols; c++) {
            if (c) PONER("|");
            PONER(T.celda[f][c]);
        }
        PONER("\n");
    }
#undef PONER
    salida[n] = '\0';
    const char *err = 0;
    int16_t dir = fs_dir_raiz(BD_CARPETA, 1, &err);
    if (dir < 0) return err ? err : "No se pudo crear la carpeta /bd";
    char arch[MAX_NOMBRE];
    archivo_de(T.nombre, arch);
    if (fs_guardar_en_dir(dir, arch, salida, &err) != 0) return err ? err : "No se pudo guardar la tabla";
    return 0;
}

/* Integridad: ¿el valor sirve para esa columna? */
static const char *bd_validar(int c, const char *v) {
    if (b_len(v) > BD_MAX_CELDA) return "Cada dato admite hasta 31 caracteres";
    for (int i = 0; v[i]; i++)
        if (v[i] == '|' || v[i] == '\n' || v[i] == '\r') return "Los datos no pueden llevar el signo |";
    if (T.col[c].tipo == T_NUMERO) {
        int32_t x;
        if (v[0] && !num_leer(v, &x)) return "Esa columna es numero: escribe un número (ej: 8 o 8.5)";
    }
    return 0;
}

/* Copia un dato al pool y lo pone en la celda */
static const char *bd_poner(int f, int c, const char *v) {
    int n = b_len(v);
    if (pool_len + n + 1 > BD_POOL) return "Demasiados cambios de una vez";
    char *d = pool + pool_len;
    for (int i = 0; i <= n; i++) d[i] = v[i];
    pool_len += n + 1;
    T.celda[f][c] = d;
    return 0;
}

static int bd_columna(const char *nombre) {
    for (int c = 0; c < T.ncols; c++) if (b_igual_ci(T.col[c].nombre, nombre)) return c;
    return -1;
}

/* INSERT: vals tiene un dato por cada columna, sin el id */
static const char *bd_insertar_fila(char **vals, int n, uint32_t *id_out) {
    if (n != T.ncols - 1) return "Cantidad de datos distinta al número de columnas";
    if (T.nfilas >= BD_MAX_FILAS) return "La tabla llegó al máximo de 500 filas";
    for (int c = 1; c < T.ncols; c++) {
        const char *e = bd_validar(c, vals[c - 1]);
        if (e) return e;
    }
    int f = T.nfilas;
    char num[12];
    u32_txt(T.siguiente, num);
    const char *e = bd_poner(f, 0, num);
    for (int c = 1; !e && c < T.ncols; c++) e = bd_poner(f, c, vals[c - 1]);
    if (e) return e;
    T.nfilas++;
    if (id_out) *id_out = T.siguiente;
    T.siguiente++;
    return 0;
}

static void bd_quitar_fila(int f) {
    for (int k = f; k < T.nfilas - 1; k++)
        for (int c = 0; c < T.ncols; c++) T.celda[k][c] = T.celda[k + 1][c];
    T.nfilas--;
}

/* ---------- Condiciones (WHERE): columna, operador y valor ---------- */
enum { OP_IGUAL, OP_DIST, OP_MAYOR, OP_MENOR, OP_MAYIG, OP_MENIG, OP_CONT };
typedef struct { int col; int op; char valor[BD_MAX_CELDA + 1]; } cond_t;
static const char *op_sql[] = { "=", "<>", ">", "<", ">=", "<=", "LIKE" };

/* "nota>=7" -> {col nota, OP_MAYIG, "7"} */
static const char *cond_leer(const char *s, cond_t *c) {
    char nom[BD_MAX_NOMBRE + 2];
    int i = 0;
    while (s[i] && s[i] != '=' && s[i] != '!' && s[i] != '<' && s[i] != '>' && s[i] != '~' && i <= BD_MAX_NOMBRE) {
        nom[i] = s[i]; i++;
    }
    nom[i] = '\0';
    if (!s[i]) return "Condición incompleta (ej: nota>7, materia=Lengua, nombre~an)";
    c->col = bd_columna(nom);
    if (c->col < 0) return "Esa columna no existe en la tabla";
    if      (s[i] == '>' && s[i + 1] == '=') { c->op = OP_MAYIG; i += 2; }
    else if (s[i] == '<' && s[i + 1] == '=') { c->op = OP_MENIG; i += 2; }
    else if (s[i] == '!' && s[i + 1] == '=') { c->op = OP_DIST;  i += 2; }
    else if (s[i] == '<' && s[i + 1] == '>') { c->op = OP_DIST;  i += 2; }
    else if (s[i] == '=') { c->op = OP_IGUAL; i++; }
    else if (s[i] == '>') { c->op = OP_MAYOR; i++; }
    else if (s[i] == '<') { c->op = OP_MENOR; i++; }
    else if (s[i] == '~') { c->op = OP_CONT;  i++; }
    else return "Operador no válido (usa = != > < >= <= ~)";
    b_cpy(c->valor, s + i, sizeof(c->valor));
    return 0;
}

/* Compara dos datos de la columna c: numéricamente si la columna es numero */
static int comparar(int c, const char *a, const char *b) {
    int32_t x, y;
    if (T.col[c].tipo == T_NUMERO && num_leer(a, &x) && num_leer(b, &y))
        return (x > y) - (x < y);
    return b_cmp_ci(a, b);
}

static int cumple(int f, const cond_t *k) {
    const char *v = T.celda[f][k->col];
    if (k->op == OP_CONT) return b_contiene_ci(v, k->valor);
    int r = comparar(k->col, v, k->valor);
    switch (k->op) {
        case OP_IGUAL: return r == 0;
        case OP_DIST:  return r != 0;
        case OP_MAYOR: return r > 0;
        case OP_MENOR: return r < 0;
        case OP_MAYIG: return r >= 0;
        default:       return r <= 0;
    }
}

/* ORDER BY: ordena una lista de filas (inserción; son pocas filas) */
static void ordenar(int *filas, int n, int col, int desc) {
    for (int i = 1; i < n; i++) {
        int x = filas[i], j = i - 1;
        while (j >= 0) {
            int r = comparar(col, T.celda[filas[j]][col], T.celda[x][col]);
            if (desc ? r >= 0 : r <= 0) break;
            filas[j + 1] = filas[j];
            j--;
        }
        filas[j + 1] = x;
    }
}

/* ======================================================================
 *  CONSOLA: comando "bd"
 * ====================================================================== */

/* Separa los argumentos por espacios; "entre comillas" es un solo dato */
#define BD_MAX_ARGS 16
static char  args_buf[256];
static char *argv_bd[BD_MAX_ARGS];

static int partir(const char *s) {
    int n = 0, p = 0;
    while (*s && n < BD_MAX_ARGS) {
        while (*s == ' ') s++;
        if (!*s) break;
        argv_bd[n++] = args_buf + p;
        int comillas = 0;
        while (*s && (comillas || *s != ' ') && p < (int)sizeof(args_buf) - 2) {
            if (*s == '"') { comillas = !comillas; s++; continue; }
            args_buf[p++] = *s++;
        }
        args_buf[p++] = '\0';
    }
    return n;
}

static void error(const char *e) {
    kset_color(0x0C); kprint("Error: "); kprint(e); kprint("\n"); kset_color(0x07);
}

static void sql(const char *s) {
    kset_color(0x08); kprint("  SQL: "); kprint(s); kset_color(0x07);
}

static void imprimir_pad(const char *s, int ancho) {
    int n = 0;
    while (s[n] && n < ancho) kputc(s[n++]);
    while (n++ < ancho) kputc(' ');
}

/* Muestra las filas indicadas como una tabla con columnas alineadas */
static void imprimir_filas(const int *filas, int n) {
    int ancho[BD_MAX_COLS];
    int total = 0;
    for (int c = 0; c < T.ncols; c++) {
        ancho[c] = b_len(T.col[c].nombre);
        for (int i = 0; i < n; i++) {
            int l = b_len(T.celda[filas[i]][c]);
            if (l > ancho[c]) ancho[c] = l;
        }
        if (ancho[c] > 20) ancho[c] = 20;
        total += ancho[c] + 2;
    }
    while (total > 78) {                 /* no cabe: achicar la columna más ancha */
        int m = 0;
        for (int c = 1; c < T.ncols; c++) if (ancho[c] > ancho[m]) m = c;
        if (ancho[m] <= 4) break;
        ancho[m]--; total--;
    }
    kset_color(0x0B);
    for (int c = 0; c < T.ncols; c++) { imprimir_pad(T.col[c].nombre, ancho[c]); kprint("  "); }
    kprint("\n");
    kset_color(0x08);
    for (int c = 0; c < T.ncols; c++) { for (int k = 0; k < ancho[c]; k++) kputc('-'); kprint("  "); }
    kprint("\n");
    kset_color(0x07);
    for (int i = 0; i < n; i++) {
        for (int c = 0; c < T.ncols; c++) {
            if (c == 0) kset_color(0x0E);
            imprimir_pad(T.celda[filas[i]][c], ancho[c]);
            if (c == 0) kset_color(0x07);
            kprint("  ");
        }
        kprint("\n");
    }
    kset_color(0x08);
    kprint_dec((uint32_t)n); kprint(n == 1 ? " fila.\n" : " filas.\n");
    kset_color(0x07);
}

static void ayuda(void) {
    kset_color(0x0D); kprint("=== Mini base de datos de ArgosOS (Mejora 7) ===\n"); kset_color(0x07);
    kprint("  bd tablas                          lista las tablas (en /bd)\n");
    kprint("  bd crear <tabla> <col> <col:numero> crea una tabla (id se pone solo)\n");
    kprint("  bd insertar <tabla> <dato> <dato>  agrega una fila (\"dos palabras\")\n");
    kprint("  bd ver <tabla>                     muestra toda la tabla\n");
    kprint("  bd buscar <tabla> [col=valor] [y col>valor] [ordenar col [desc]]\n");
    kprint("     operadores: =  !=  >  <  >=  <=  ~ (contiene)\n");
    kprint("  bd cambiar <tabla> <id> <col>=<valor>  cambia datos de una fila\n");
    kprint("  bd borrar <tabla> <condición>      borra filas (ej: id=3)\n");
    kprint("  bd resumen <tabla> <col> [por <col>]  cuenta, mínimo, máximo, promedio\n");
    kprint("  bd eliminar <tabla>                borra la tabla (solo Administrador)\n");
    kprint("  bd ejemplo                         crea las tablas notas e inventario\n");
    kset_color(0x08);
    kprint("  Ej: bd buscar notas materia=Lengua y nota>=7 ordenar nota desc\n");
    kprint("  Modo Fácil: Aplicaciones -> 5. Base de Datos\n");
    kset_color(0x07);
}

static void cmd_tablas(void) {
    int16_t dir = fs_dir_raiz(BD_CARPETA, 0, 0);
    static fs_item_t items[MAX_NODOS];
    int n = (dir < 0) ? 0 : fs_listar_hijos(dir, items, MAX_NODOS);
    int hay = 0;
    kset_color(0x0D); kprint("Tablas en /bd:\n"); kset_color(0x07);
    for (int i = 0; i < n; i++) {
        int l = b_len(items[i].nombre), le = b_len(BD_EXT);
        if (items[i].tipo != NODO_ARCH || l <= le || !b_igual(items[i].nombre + l - le, BD_EXT)) continue;
        char nom[BD_MAX_NOMBRE + 1];
        b_cpy(nom, items[i].nombre, (l - le + 1) < (int)sizeof(nom) ? (l - le + 1) : (int)sizeof(nom));
        if (bd_cargar(nom)) continue;
        hay = 1;
        kprint("  "); kset_color(0x0E); imprimir_pad(nom, 16); kset_color(0x07);
        kprint_dec((uint32_t)T.nfilas); kprint(" fila(s)   columnas: ");
        for (int c = 0; c < T.ncols; c++) {
            if (c) kprint(", ");
            kprint(T.col[c].nombre);
            if (T.col[c].tipo == T_NUMERO) kprint("(#)");
        }
        kprint("\n");
    }
    if (!hay) kprint("  (ninguna; prueba: bd ejemplo)\n");
    sql(".tables  (comando de sqlite3)\n");
}

static void cmd_crear(int argc) {
    if (argc < 3) { kprint("Uso: bd crear <tabla> <columna> [columna:numero] ...\n"); return; }
    const char *tabla = argv_bd[1];
    if (!nombre_ok(tabla)) { error("Nombre de tabla no válido (letras, números y _, hasta 15)"); return; }
    if (!bd_cargar(tabla)) { error("Ya existe una tabla con ese nombre"); return; }
    if (argc - 2 > BD_MAX_COLS - 1) { error("Máximo 7 columnas"); return; }
    T.ncols = 0; T.nfilas = 0; T.siguiente = 1; pool_len = 0;
    b_cpy(T.nombre, tabla, sizeof(T.nombre));
    b_cpy(T.col[0].nombre, "id", 3); T.col[0].tipo = T_NUMERO; T.ncols = 1;
    for (int i = 2; i < argc; i++) {
        char *s = argv_bd[i], *dos = s;
        while (*dos && *dos != ':') dos++;
        uint8_t tipo = T_TEXTO;
        if (*dos) {
            *dos++ = '\0';
            if (b_igual(dos, "numero") || b_igual(dos, "número") || b_igual(dos, "num")) tipo = T_NUMERO;
            else if (!b_igual(dos, "texto") && !b_igual(dos, "txt")) { error("Tipo no válido: usa :texto o :numero"); return; }
        }
        if (!nombre_ok(s)) { error("Nombre de columna no válido (letras, números y _)"); return; }
        if (bd_columna(s) >= 0) { error("Hay dos columnas con el mismo nombre (id lo pone ArgosOS)"); return; }
        b_cpy(T.col[T.ncols].nombre, s, BD_MAX_NOMBRE + 1);
        T.col[T.ncols].tipo = tipo;
        T.ncols++;
    }
    const char *e = bd_guardar();
    if (e) { error(e); return; }
    audit_registrar(LOG_INFO, kernel_usuario_corto(), "BD_CREAR", tabla);
    kset_color(0x0A); kprint("Tabla '"); kprint(tabla); kprint("' creada en /bd/"); kprint(tabla); kprint(BD_EXT); kprint("\n");
    kset_color(0x07);
    kprint("  SQL: CREATE TABLE "); kprint(tabla); kprint(" (id INTEGER PRIMARY KEY");
    for (int c = 1; c < T.ncols; c++) {
        kprint(", "); kprint(T.col[c].nombre); kprint(T.col[c].tipo == T_NUMERO ? " REAL" : " TEXT");
    }
    kprint(");\n");
}

static void cmd_insertar(int argc) {
    if (argc < 3) { kprint("Uso: bd insertar <tabla> <dato> <dato> ...\n"); return; }
    const char *e = bd_cargar(argv_bd[1]);
    if (e) { error(e); return; }
    if (argc - 2 != T.ncols - 1) {
        kset_color(0x0C); kprint("Error: la tabla tiene "); kprint_dec((uint32_t)(T.ncols - 1));
        kprint(" columna(s) para llenar: ");
        for (int c = 1; c < T.ncols; c++) { if (c > 1) kprint(", "); kprint(T.col[c].nombre); }
        kprint("\n"); kset_color(0x07);
        kprint("  (un dato con espacios va entre comillas: \"Ana Pérez\")\n");
        return;
    }
    uint32_t id = 0;
    e = bd_insertar_fila(&argv_bd[2], argc - 2, &id);
    if (!e) e = bd_guardar();
    if (e) { error(e); return; }
    kset_color(0x0A); kprint("Fila agregada con id "); kprint_dec(id); kprint(".\n"); kset_color(0x07);
    kprint("  SQL: INSERT INTO "); kprint(T.nombre); kprint(" VALUES (");
    for (int i = 2; i < argc; i++) {
        if (i > 2) kprint(", ");
        if (T.col[i - 1].tipo == T_TEXTO) kputc('\'');
        kprint(argv_bd[i]);
        if (T.col[i - 1].tipo == T_TEXTO) kputc('\'');
    }
    kprint(");\n");
}

/* bd ver / bd buscar: condiciones, "y", "ordenar col [desc]" y "limite n" */
static void cmd_buscar(int argc, int solo_ver) {
    if (argc < 2) { kprint("Uso: bd buscar <tabla> [col=valor] [y ...] [ordenar col [desc]] [limite n]\n"); return; }
    const char *e = bd_cargar(argv_bd[1]);
    if (e) { error(e); return; }
    cond_t conds[4];
    int nc = 0, col_orden = -1, desc = 0, limite = 0;
    for (int i = 2; i < argc && !solo_ver; i++) {
        const char *a = argv_bd[i];
        if (b_igual(a, "y") || b_igual(a, "and")) continue;
        if (b_igual(a, "ordenar") || b_igual(a, "orden")) {
            if (i + 1 >= argc) { error("Falta la columna después de ordenar"); return; }
            col_orden = bd_columna(argv_bd[++i]);
            if (col_orden < 0) { error("Esa columna no existe en la tabla"); return; }
            if (i + 1 < argc && (b_igual(argv_bd[i + 1], "desc") || b_igual(argv_bd[i + 1], "mayor"))) { desc = 1; i++; }
            else if (i + 1 < argc && b_igual(argv_bd[i + 1], "asc")) i++;
            continue;
        }
        if (b_igual(a, "limite") || b_igual(a, "límite")) {
            if (i + 1 >= argc) { error("Falta el número después de limite"); return; }
            int32_t v;
            if (!num_leer(argv_bd[++i], &v) || v <= 0) { error("El límite debe ser un número"); return; }
            limite = v / 100;
            continue;
        }
        if (nc >= 4) { error("Máximo 4 condiciones"); return; }
        e = cond_leer(a, &conds[nc]);
        if (e) { error(e); return; }
        nc++;
    }
    static int filas[BD_MAX_FILAS];
    int n = 0;
    for (int f = 0; f < T.nfilas; f++) {
        int ok = 1;
        for (int k = 0; k < nc && ok; k++) ok = cumple(f, &conds[k]);
        if (ok) filas[n++] = f;
    }
    if (col_orden >= 0) ordenar(filas, n, col_orden, desc);
    if (limite > 0 && n > limite) n = limite;

    /* SQL equivalente (para la documentación y la clase) */
    kset_color(0x08);
    kprint("  SQL: SELECT * FROM "); kprint(T.nombre);
    for (int k = 0; k < nc; k++) {
        kprint(k == 0 ? " WHERE " : " AND ");
        kprint(T.col[conds[k].col].nombre); kputc(' '); kprint(op_sql[conds[k].op]); kputc(' ');
        int txt = (T.col[conds[k].col].tipo == T_TEXTO || conds[k].op == OP_CONT);
        if (txt) kputc('\'');
        if (conds[k].op == OP_CONT) kputc('%');
        kprint(conds[k].valor);
        if (conds[k].op == OP_CONT) kputc('%');
        if (txt) kputc('\'');
    }
    if (col_orden >= 0) { kprint(" ORDER BY "); kprint(T.col[col_orden].nombre); if (desc) kprint(" DESC"); }
    if (limite > 0) { kprint(" LIMIT "); kprint_dec((uint32_t)limite); }
    kprint(";\n");
    kset_color(0x07);
    imprimir_filas(filas, n);
}

static void cmd_cambiar(int argc) {
    if (argc < 4) { kprint("Uso: bd cambiar <tabla> <id> <columna>=<valor> ...\n"); return; }
    const char *e = bd_cargar(argv_bd[1]);
    if (e) { error(e); return; }
    int f = -1;
    for (int i = 0; i < T.nfilas; i++) if (b_igual(T.celda[i][0], argv_bd[2])) { f = i; break; }
    if (f < 0) { error("No hay ninguna fila con ese id"); return; }
    static char set_sql[160];
    int ls = 0;
    set_sql[0] = '\0';
    for (int i = 3; i < argc; i++) {
        char *s = argv_bd[i], *ig = s;
        while (*ig && *ig != '=') ig++;
        if (!*ig) { error("Escribe columna=valor (ej: nota=10)"); return; }
        *ig++ = '\0';
        /* para mostrar el SQL: "nota = 10, materia = 'Lengua'" */
        const char *trozos[] = { ls ? ", " : "", s, " = ", "", ig, "" };
        int es_txt = bd_columna(s) >= 0 && T.col[bd_columna(s)].tipo == T_TEXTO;
        if (es_txt) { trozos[3] = "'"; trozos[5] = "'"; }
        for (int t = 0; t < 6; t++) for (const char *q = trozos[t]; *q && ls < 158; q++) set_sql[ls++] = *q;
        set_sql[ls] = '\0';
        int c = bd_columna(s);
        if (c < 0) { error("Esa columna no existe en la tabla"); return; }
        if (c == 0) { error("El id es la clave primaria: no se cambia"); return; }
        e = bd_validar(c, ig);
        if (!e) e = bd_poner(f, c, ig);
        if (e) { error(e); return; }
    }
    e = bd_guardar();
    if (e) { error(e); return; }
    kset_color(0x0A); kprint("Fila "); kprint(argv_bd[2]); kprint(" actualizada.\n"); kset_color(0x07);
    kset_color(0x08);
    kprint("  SQL: UPDATE "); kprint(T.nombre); kprint(" SET "); kprint(set_sql);
    kprint(" WHERE id = "); kprint(argv_bd[2]); kprint(";\n");
    kset_color(0x07);
    int una[1] = { f };
    imprimir_filas(una, 1);
}

static void cmd_borrar(int argc) {
    if (argc < 3) { kprint("Uso: bd borrar <tabla> <condición>   (ej: bd borrar notas id=3)\n"); return; }
    const char *e = bd_cargar(argv_bd[1]);
    if (e) { error(e); return; }
    cond_t k;
    e = cond_leer(argv_bd[2], &k);
    if (e) { error(e); return; }
    int borradas = 0;
    for (int f = T.nfilas - 1; f >= 0; f--) if (cumple(f, &k)) { bd_quitar_fila(f); borradas++; }
    if (borradas == 0) { kprint("Ninguna fila cumple la condición. No se borró nada.\n"); return; }
    e = bd_guardar();
    if (e) { error(e); return; }
    kset_color(0x0A); kprint_dec((uint32_t)borradas); kprint(" fila(s) borrada(s).\n"); kset_color(0x07);
    kprint("  SQL: DELETE FROM "); kprint(T.nombre); kprint(" WHERE ");
    kprint(T.col[k.col].nombre); kputc(' '); kprint(op_sql[k.op]); kputc(' '); kprint(k.valor); kprint(";\n");
}

/* Estadísticas de una columna numero sobre un grupo de filas */
typedef struct { uint32_t n; int32_t min, max; int32_t suma; } stats_t;

static void stats_fila(stats_t *s, const char *v) {
    int32_t x;
    if (!num_leer(v, &x)) return;
    if (s->n == 0 || x < s->min) s->min = x;
    if (s->n == 0 || x > s->max) s->max = x;
    s->suma += x;
    s->n++;
}

static void stats_imprimir(const stats_t *s) {
    char t[16];
    kprint("cuenta "); kprint_dec(s->n);
    if (!s->n) return;
    kprint("  mín "); num_txt(s->min, t); kprint(t);
    kprint("  máx "); num_txt(s->max, t); kprint(t);
    kprint("  promedio "); num_txt(s->suma / (int32_t)s->n, t); kprint(t);
}

static void cmd_resumen(int argc) {
    if (argc < 3) { kprint("Uso: bd resumen <tabla> <columna numero> [por <columna>]\n"); return; }
    const char *e = bd_cargar(argv_bd[1]);
    if (e) { error(e); return; }
    int c = bd_columna(argv_bd[2]);
    if (c < 0) { error("Esa columna no existe en la tabla"); return; }
    if (T.col[c].tipo != T_NUMERO) { error("El resumen se hace sobre una columna numero"); return; }
    int g = -1;
    if (argc >= 5 && b_igual(argv_bd[3], "por")) {
        g = bd_columna(argv_bd[4]);
        if (g < 0) { error("La columna de 'por' no existe"); return; }
    }
    kset_color(0x0D); kprint("Resumen de "); kprint(T.col[c].nombre); kprint(" en "); kprint(T.nombre); kprint(":\n");
    kset_color(0x07);
    if (g < 0) {
        stats_t s = { 0, 0, 0, 0 };
        for (int f = 0; f < T.nfilas; f++) stats_fila(&s, T.celda[f][c]);
        kprint("  "); stats_imprimir(&s); kprint("\n");
        kset_color(0x08);
        kprint("  SQL: SELECT COUNT(*), MIN("); kprint(T.col[c].nombre); kprint("), MAX("); kprint(T.col[c].nombre);
        kprint("), AVG("); kprint(T.col[c].nombre); kprint(") FROM "); kprint(T.nombre); kprint(";\n");
        kset_color(0x07);
        return;
    }
    /* GROUP BY: un grupo por cada valor distinto de la columna g */
    static int hecho[BD_MAX_FILAS];
    for (int f = 0; f < T.nfilas; f++) hecho[f] = 0;
    for (int f = 0; f < T.nfilas; f++) {
        if (hecho[f]) continue;
        stats_t s = { 0, 0, 0, 0 };
        for (int h = f; h < T.nfilas; h++) {
            if (!hecho[h] && b_igual_ci(T.celda[h][g], T.celda[f][g])) { hecho[h] = 1; stats_fila(&s, T.celda[h][c]); }
        }
        kprint("  "); kset_color(0x0E); imprimir_pad(T.celda[f][g][0] ? T.celda[f][g] : "(vacío)", 18); kset_color(0x07);
        stats_imprimir(&s); kprint("\n");
    }
    kset_color(0x08);
    kprint("  SQL: SELECT "); kprint(T.col[g].nombre); kprint(", COUNT(*), AVG("); kprint(T.col[c].nombre);
    kprint(") FROM "); kprint(T.nombre); kprint(" GROUP BY "); kprint(T.col[g].nombre); kprint(";\n");
    kset_color(0x07);
}

static void cmd_eliminar(int argc) {
    if (argc < 2) { kprint("Uso: bd eliminar <tabla>\n"); return; }
    const char *e = bd_cargar(argv_bd[1]);
    if (e) { error(e); return; }
    char arch[MAX_NOMBRE];
    archivo_de(argv_bd[1], arch);
    int16_t dir = fs_dir_raiz(BD_CARPETA, 0, 0);
    if (fs_borrar_en_dir(dir, arch, &e) != 0) { error(e); return; }
    kset_color(0x0A); kprint("Tabla '"); kprint(argv_bd[1]); kprint("' eliminada.\n"); kset_color(0x07);
    kprint("  SQL: DROP TABLE "); kprint(argv_bd[1]); kprint(";\n");
}

/* Tablas de ejemplo pensadas para la escuela */
static const char *crear_ejemplos(void) {
    static const char *notas[][3] = {
        { "Ana Torres", "Matematica", "9.5" }, { "Luis Mora", "Matematica", "7" },
        { "Carla Ruiz", "Lengua", "8.75" },   { "Pedro Vera", "Lengua", "6" },
        { "Ana Torres", "Lengua", "10" },     { "Luis Mora", "Ciencias", "8" },
        { "Carla Ruiz", "Ciencias", "9" },    { "Pedro Vera", "Matematica", "5.5" },
    };
    static const char *inv[][3] = {
        { "Cuaderno", "Utiles", "40" }, { "Lapiz", "Utiles", "120" },
        { "Pelota", "Deportes", "6" },  { "Silla", "Muebles", "35" },
        { "Mesa", "Muebles", "12" },    { "Borrador", "Utiles", "60" },
    };
    const char *e;
    if (bd_cargar("notas")) {
        T.ncols = 4; T.nfilas = 0; T.siguiente = 1; pool_len = 0;
        b_cpy(T.nombre, "notas", sizeof(T.nombre));
        b_cpy(T.col[0].nombre, "id", 16);         T.col[0].tipo = T_NUMERO;
        b_cpy(T.col[1].nombre, "estudiante", 16); T.col[1].tipo = T_TEXTO;
        b_cpy(T.col[2].nombre, "materia", 16);    T.col[2].tipo = T_TEXTO;
        b_cpy(T.col[3].nombre, "nota", 16);       T.col[3].tipo = T_NUMERO;
        for (int i = 0; i < 8; i++) {
            if ((e = bd_insertar_fila((char **)notas[i], 3, 0))) return e;
        }
        if ((e = bd_guardar())) return e;
    }
    if (bd_cargar("inventario")) {
        T.ncols = 4; T.nfilas = 0; T.siguiente = 1; pool_len = 0;
        b_cpy(T.nombre, "inventario", sizeof(T.nombre));
        b_cpy(T.col[0].nombre, "id", 16);         T.col[0].tipo = T_NUMERO;
        b_cpy(T.col[1].nombre, "articulo", 16);   T.col[1].tipo = T_TEXTO;
        b_cpy(T.col[2].nombre, "categoria", 16);  T.col[2].tipo = T_TEXTO;
        b_cpy(T.col[3].nombre, "cantidad", 16);   T.col[3].tipo = T_NUMERO;
        for (int i = 0; i < 6; i++) {
            if ((e = bd_insertar_fila((char **)inv[i], 3, 0))) return e;
        }
        if ((e = bd_guardar())) return e;
    }
    return 0;
}

void bd_cmd(const char *args) {
    SECCION_CRITICA;
    int argc = partir(args);
    if (argc == 0 || b_igual(argv_bd[0], "ayuda") || b_igual(argv_bd[0], "help")) { ayuda(); return; }
    /* argv_bd[0] es la orden; se corre todo un lugar para que argv_bd[1] sea la tabla */
    const char *orden = argv_bd[0];
    if      (b_igual(orden, "tablas"))   cmd_tablas();
    else if (b_igual(orden, "crear"))    cmd_crear(argc);
    else if (b_igual(orden, "insertar") || b_igual(orden, "agregar")) cmd_insertar(argc);
    else if (b_igual(orden, "ver"))      cmd_buscar(argc, 1);
    else if (b_igual(orden, "buscar"))   cmd_buscar(argc, 0);
    else if (b_igual(orden, "cambiar"))  cmd_cambiar(argc);
    else if (b_igual(orden, "borrar"))   cmd_borrar(argc);
    else if (b_igual(orden, "resumen"))  cmd_resumen(argc);
    else if (b_igual(orden, "eliminar")) cmd_eliminar(argc);
    else if (b_igual(orden, "ejemplo")) {
        const char *e = crear_ejemplos();
        if (e) { error(e); return; }
        kset_color(0x0A); kprint("Tablas de ejemplo listas: notas e inventario.\n"); kset_color(0x07);
        kprint("  Prueba: bd ver notas   |   bd resumen notas nota por materia\n");
    }
    else { error("Orden desconocida."); ayuda(); }
}

/* ======================================================================
 *  MODO FÁCIL: pantallas con menús (para quien no usa comandos)
 * ====================================================================== */

static void barra(const char *t, int aviso) {
    char v[81];
    for (int i = 0; i < 80; i++) v[i] = ' ';
    v[80] = '\0';
    kvga_texto_en(0, 24, kcol_barra(), v);
    kvga_texto_en(1, 24, aviso ? (uint8_t)((kcol_barra() & 0xF0) | 0x0E) : kcol_barra(), t);
}

static void texto_ancho(int x, int y, uint8_t col, const char *s, int ancho) {
    char b[81];
    int i = 0;
    while (s[i] && i < ancho && i < 80) { b[i] = s[i]; i++; }
    while (i < ancho && i < 80) b[i++] = ' ';
    b[i] = '\0';
    kvga_texto_en(x, y, col, b);
}

/* Pide un texto en una caja. buf puede traer un valor inicial. 1 = Enter, 0 = ESC */
static int pedir(const char *titulo, const char *etiqueta, const char *ayuda_txt, char *buf, int max) {
    int len = b_len(buf);
    while (1) {
        kvga_dibujar_caja(8, 8, 64, 9, kcol_caja(), kcol_borde());
        kvga_texto_en(10, 9, kcol_caja_tit(), titulo);
        kvga_texto_en(10, 11, kcol_caja(), etiqueta);
        texto_ancho(10, 12, 0x0F, "", 58);
        int off = len > 56 ? len - 56 : 0;
        kvga_texto_en(11, 12, 0x0F, buf + off);
        kvga_texto_en(10, 14, kcol_caja(), ayuda_txt);
        barra("Escribe y pulsa Enter | ESC: Cancelar", 0);
        kset_cursor(11 + len - off, 12);
        int k = teclado_getkey();
        if (k == KEY_ESC) return 0;
        if (k == KEY_ENTER) return 1;
        if (k == KEY_BS) { if (len > 0) buf[--len] = '\0'; }
        else if (k >= 32 && k < 255 && k != 127 && len + 1 < max) { buf[len++] = (char)k; buf[len] = '\0'; }
    }
}

static int confirmar(const char *pregunta) {
    barra(pregunta, 1);
    while (1) {
        int k = teclado_getkey();
        if (k == 's' || k == 'S') return 1;
        if (k == 'n' || k == 'N' || k == KEY_ESC) return 0;
    }
}

/* Formulario: pide un dato por cada columna (agregar o cambiar una fila) */
static const char *formulario(int f, const char *titulo) {
    static char datos[BD_MAX_COLS][BD_MAX_CELDA + 1];
    static char *vals[BD_MAX_COLS];
    for (int c = 1; c < T.ncols; c++) {
        b_cpy(datos[c], f >= 0 ? T.celda[f][c] : "", BD_MAX_CELDA + 1);
        char etiq[48];
        b_cpy(etiq, T.col[c].nombre, 20);
        int l = b_len(etiq);
        b_cpy(etiq + l, T.col[c].tipo == T_NUMERO ? " (número):" : ":", 20);
        while (1) {
            if (!pedir(titulo, etiq, T.col[c].tipo == T_NUMERO ? "Ejemplo: 8 o 8.5" : "Hasta 31 caracteres",
                       datos[c], BD_MAX_CELDA + 1))
                return "Cancelado: no se guardó nada";
            const char *e = bd_validar(c, datos[c]);
            if (!e) break;
            barra(e, 1);
            teclado_getkey();
        }
        vals[c - 1] = datos[c];
    }
    const char *e = 0;
    if (f < 0) e = bd_insertar_fila(vals, T.ncols - 1, 0);
    else for (int c = 1; c < T.ncols && !e; c++) e = bd_poner(f, c, vals[c - 1]);
    if (!e) e = bd_guardar();
    return e;
}

/* Ventana con el resumen de cada columna numero */
static void ventana_resumen(void) {
    kvga_dibujar_caja(6, 6, 68, 12, kcol_caja(), kcol_borde());
    kvga_texto_en(8, 7, kcol_caja_tit(), "RESUMEN (COUNT, MIN, MAX, AVG)");
    int y = 9, hay = 0;
    for (int c = 1; c < T.ncols && y < 16; c++) {
        if (T.col[c].tipo != T_NUMERO) continue;
        stats_t s = { 0, 0, 0, 0 };
        for (int f = 0; f < T.nfilas; f++) stats_fila(&s, T.celda[f][c]);
        char lin[80], t[16];
        int p = 0;
        const char *partes[8];
        char n1[12], mn[16], mx[16], pr[16];
        u32_txt(s.n, n1);
        num_txt(s.n ? s.min : 0, mn); num_txt(s.n ? s.max : 0, mx);
        num_txt(s.n ? s.suma / (int32_t)s.n : 0, pr);
        partes[0] = T.col[c].nombre; partes[1] = ": cuenta "; partes[2] = n1;
        partes[3] = "  mín "; partes[4] = mn; partes[5] = "  máx "; partes[6] = mx; partes[7] = 0;
        for (int i = 0; partes[i]; i++) for (const char *q = partes[i]; *q && p < 70; q++) lin[p++] = *q;
        lin[p] = '\0';
        kvga_texto_en(9, y, kcol_caja(), lin);
        b_cpy(t, "  promedio ", 16);
        kvga_texto_en(9, y + 1, kcol_caja(), t);
        kvga_texto_en(20, y + 1, kcol_ok(), pr);
        y += 3;
        hay = 1;
    }
    if (!hay) kvga_texto_en(9, 9, kcol_caja(), "Esta tabla no tiene columnas de tipo número.");
    barra("Pulsa una tecla para volver", 0);
    teclado_getkey();
}

/* Pantalla de una tabla: ver, agregar, cambiar, borrar, buscar y ordenar */
static void ver_tabla(const char *nombre) {
    static char filtro[BD_MAX_CELDA + 1];
    static int vista[BD_MAX_FILAS];
    filtro[0] = '\0';
    int sel = 0, desde = 0, col_orden = -1, desc = 0;
    const char *aviso = 0;
    while (1) {
        const char *e = bd_cargar(nombre);
        if (e) { barra(e, 1); teclado_getkey(); return; }
        /* filas que se ven: filtro (contiene en cualquier columna) + orden */
        int n = 0;
        for (int f = 0; f < T.nfilas; f++) {
            int ok = !filtro[0];
            for (int c = 0; c < T.ncols && !ok; c++) ok = b_contiene_ci(T.celda[f][c], filtro);
            if (ok) vista[n++] = f;
        }
        if (col_orden >= 0) ordenar(vista, n, col_orden, desc);
        if (sel >= n) sel = n > 0 ? n - 1 : 0;
        if (sel < desde) desde = sel;
        if (sel >= desde + 15) desde = sel - 14;

        char tit[60];
        b_cpy(tit, "ARGOS - BASE DE DATOS: ", 60);
        b_cpy(tit + b_len(tit), nombre, 20);
        kvga_barra_titulo(tit);
        kvga_limpiar_area(1, 23, kcol_fondo());

        /* anchos de columna para que todo quepa en 78 caracteres */
        int ancho[BD_MAX_COLS], total = 0;
        for (int c = 0; c < T.ncols; c++) {
            ancho[c] = b_len(T.col[c].nombre);
            for (int i = 0; i < n; i++) { int l = b_len(T.celda[vista[i]][c]); if (l > ancho[c]) ancho[c] = l; }
            if (ancho[c] > 22) ancho[c] = 22;
            total += ancho[c] + 2;
        }
        while (total > 78) {
            int m = 0;
            for (int c = 1; c < T.ncols; c++) if (ancho[c] > ancho[m]) m = c;
            if (ancho[m] <= 4) break;
            ancho[m]--; total--;
        }
        int x = 1;
        for (int c = 0; c < T.ncols; c++) {
            char cab[24];
            b_cpy(cab, T.col[c].nombre, 20);
            texto_ancho(x, 2, kcol_acento(), cab, ancho[c]);
            x += ancho[c] + 2;
        }
        char linea[80];
        for (int i = 0; i < 78; i++) linea[i] = '-';
        linea[78] = '\0';
        kvga_texto_en(1, 3, kcol_tenue(), linea);
        for (int r = 0; r < 15 && desde + r < n; r++) {
            int f = vista[desde + r];
            uint8_t col = (desde + r == sel) ? kcol_sel() : kcol_fondo();
            if (desde + r == sel) texto_ancho(0, 4 + r, col, "", 80);
            x = 1;
            for (int c = 0; c < T.ncols; c++) {
                texto_ancho(x, 4 + r, c == 0 && desde + r != sel ? kcol_dato() : col, T.celda[f][c], ancho[c]);
                x += ancho[c] + 2;
            }
        }
        if (n == 0) kvga_texto_en(3, 5, kcol_tenue(), filtro[0] ? "Ninguna fila contiene ese texto." : "La tabla está vacía. Pulsa A para agregar la primera fila.");

        char est[80], num[12];
        int p = 0;
        const char *a = "Filas: ";
        while (*a) est[p++] = *a++;
        u32_txt((uint32_t)T.nfilas, num); for (a = num; *a; ) est[p++] = *a++;
        if (filtro[0]) {
            a = "  |  Mostrando "; while (*a) est[p++] = *a++;
            u32_txt((uint32_t)n, num); for (a = num; *a; ) est[p++] = *a++;
            a = " con \""; while (*a) est[p++] = *a++;
            for (a = filtro; *a && p < 70; ) est[p++] = *a++;
            est[p++] = '"';
        }
        if (col_orden >= 0) {
            a = "  |  Orden: "; while (*a) est[p++] = *a++;
            for (a = T.col[col_orden].nombre; *a; ) est[p++] = *a++;
            a = desc ? " (de mayor a menor)" : " (de menor a mayor)"; while (*a && p < 78) est[p++] = *a++;
        }
        est[p] = '\0';
        kvga_texto_en(1, 20, kcol_tenue(), est);
        kvga_texto_en(1, 21, kcol_tenue(), "A: Agregar  C: Cambiar  D: Borrar  B: Buscar  O: Ordenar  R: Resumen");
        if (aviso) { barra(aviso, 1); aviso = 0; }
        else barra("Flechas: moverse | Letras de arriba: acciones | ESC: Volver a las tablas", 0);
        kset_cursor(1, 4 + (sel - desde));

        int k = teclado_getkey();
        if (k == KEY_ESC) return;
        else if (k == KEY_UP && sel > 0) sel--;
        else if (k == KEY_DOWN && sel + 1 < n) sel++;
        else if (k == KEY_PGUP) { sel -= 15; if (sel < 0) sel = 0; }
        else if (k == KEY_PGDN) { sel += 15; if (sel >= n) sel = n > 0 ? n - 1 : 0; }
        else if (k == 'a' || k == 'A') {
            e = formulario(-1, "AGREGAR UNA FILA");
            aviso = e ? e : "Fila agregada y guardada en la tabla.";
            if (!e) sel = n;
        } else if ((k == 'c' || k == 'C') && n > 0) {
            e = formulario(vista[sel], "CAMBIAR LA FILA ELEGIDA");
            aviso = e ? e : "Fila actualizada.";
        } else if ((k == 'd' || k == 'D') && n > 0) {
            char preg[70];
            b_cpy(preg, "¿Borrar la fila con id ", 70);
            b_cpy(preg + b_len(preg), T.celda[vista[sel]][0], 10);
            b_cpy(preg + b_len(preg), "? (S/N)", 10);
            if (confirmar(preg)) {
                bd_quitar_fila(vista[sel]);
                e = bd_guardar();
                aviso = e ? e : "Fila borrada.";
            }
        } else if (k == 'b' || k == 'B') {
            pedir("BUSCAR", "Texto a buscar (vacío = ver todo):", "Busca en todas las columnas", filtro, sizeof(filtro));
            sel = 0; desde = 0;
        } else if (k == 'o' || k == 'O') {
            /* cada O pasa a la siguiente columna; en cada una, primero de menor a mayor */
            if (col_orden >= 0 && !desc) desc = 1;
            else { desc = 0; col_orden++; if (col_orden >= T.ncols) col_orden = -1; }
        } else if (k == 'r' || k == 'R') {
            ventana_resumen();
        }
    }
}

/* Primera pantalla: lista de tablas */
void bd_pantalla(void) {
    SECCION_CRITICA;
    static char nombres[32][BD_MAX_NOMBRE + 1];
    static int  filas_de[32];
    int sel = 0;
    const char *aviso = 0;
    while (1) {
        int16_t dir = fs_dir_raiz(BD_CARPETA, 0, 0);
        static fs_item_t items[MAX_NODOS];
        int ni = (dir < 0) ? 0 : fs_listar_hijos(dir, items, MAX_NODOS);
        int n = 0;
        for (int i = 0; i < ni && n < 32; i++) {
            int l = b_len(items[i].nombre), le = b_len(BD_EXT);
            if (items[i].tipo != NODO_ARCH || l <= le || !b_igual(items[i].nombre + l - le, BD_EXT)) continue;
            b_cpy(nombres[n], items[i].nombre, (l - le + 1) < BD_MAX_NOMBRE + 1 ? (l - le + 1) : BD_MAX_NOMBRE + 1);
            filas_de[n] = bd_cargar(nombres[n]) ? -1 : T.nfilas;
            n++;
        }
        if (sel >= n) sel = n > 0 ? n - 1 : 0;

        kvga_barra_titulo("ARGOS - BASE DE DATOS (notas, inventario y más)");
        kvga_limpiar_area(1, 23, kcol_fondo());
        kvga_dibujar_caja(8, 2, 64, 18, kcol_caja(), kcol_borde());
        kvga_texto_en(10, 3, kcol_caja_tit(), "MIS TABLAS");
        kvga_texto_en(40, 3, kcol_caja(), "(guardadas en /bd)");
        if (n == 0) {
            kvga_texto_en(10, 6, kcol_caja(), "Todavía no hay tablas.");
            kvga_texto_en(10, 8, kcol_caja(), "Pulsa E para crear dos de ejemplo:");
            kvga_texto_en(12, 9, kcol_caja(), "notas      (estudiante, materia, nota)");
            kvga_texto_en(12, 10, kcol_caja(), "inventario (artículo, categoría, cantidad)");
            kvga_texto_en(10, 12, kcol_caja(), "O pulsa N para crear tu propia tabla.");
        }
        for (int i = 0; i < n && i < 14; i++) {
            uint8_t col = (i == sel) ? kcol_sel() : kcol_caja();
            texto_ancho(10, 5 + i, col, "", 60);
            kvga_texto_en(11, 5 + i, col, i == sel ? "> " : "  ");
            kvga_texto_en(13, 5 + i, col, nombres[i]);
            char num[12];
            if (filas_de[i] >= 0) {
                u32_txt((uint32_t)filas_de[i], num);
                kvga_texto_en(36, 5 + i, col, num);
                kvga_texto_en(36 + b_len(num), 5 + i, col, " fila(s)");
            } else kvga_texto_en(36, 5 + i, col, "(dañada)");
        }
        kvga_texto_en(6, 21, kcol_acento(), "Para programadores: ");
        kvga_texto_en(26, 21, kcol_fondo(), "en la consola, comando bd (bd ayuda).");
        if (aviso) { barra(aviso, 1); aviso = 0; }
        else barra("Enter: Abrir | N: Nueva tabla | E: Tablas de ejemplo | X: Eliminar | ESC: Volver", 0);
        kset_cursor(11, 5 + sel);

        int k = teclado_getkey();
        if (k == KEY_ESC) return;
        else if (k == KEY_UP && sel > 0) sel--;
        else if (k == KEY_DOWN && sel + 1 < n) sel++;
        else if (k == KEY_ENTER && n > 0) ver_tabla(nombres[sel]);
        else if (k == 'e' || k == 'E') {
            const char *e = crear_ejemplos();
            aviso = e ? e : "Listo: tablas notas e inventario (las que ya existían no se tocan).";
        } else if (k == 'x' || k == 'X') {
            if (n > 0) {
                char preg[70];
                b_cpy(preg, "¿Eliminar la tabla ", 70);
                b_cpy(preg + b_len(preg), nombres[sel], 20);
                b_cpy(preg + b_len(preg), " y todos sus datos? (S/N)", 30);
                if (confirmar(preg)) {
                    char arch[MAX_NOMBRE];
                    const char *e = 0;
                    archivo_de(nombres[sel], arch);
                    aviso = (fs_borrar_en_dir(dir, arch, &e) == 0) ? "Tabla eliminada." : e;
                }
            }
        } else if (k == 'n' || k == 'N') {
            char nom[BD_MAX_NOMBRE + 1] = "";
            char cols[64] = "";
            if (!pedir("NUEVA TABLA (1 de 2)", "Nombre de la tabla:", "Letras, números y _ (ej: asistencia)", nom, sizeof(nom)))
                continue;
            if (!pedir("NUEVA TABLA (2 de 2)", "Columnas separadas por espacios:",
                       "Ej: nombre curso edad:numero  (id se pone solo)", cols, sizeof(cols)))
                continue;
            /* se arma "crear <tabla> <columnas>" y se usa el mismo código que la consola */
            static char linea[96];
            b_cpy(linea, "crear ", 96);
            b_cpy(linea + 6, nom, 20);
            int l = b_len(linea);
            linea[l++] = ' ';
            b_cpy(linea + l, cols, 96 - l);
            int argc = partir(linea);
            if (argc < 3) { aviso = "Escribe al menos una columna"; continue; }
            if (!nombre_ok(argv_bd[1])) { aviso = "Nombre de tabla no válido (letras, números y _)"; continue; }
            if (!bd_cargar(argv_bd[1])) { aviso = "Ya existe una tabla con ese nombre"; continue; }
            if (argc - 2 > BD_MAX_COLS - 1) { aviso = "Máximo 7 columnas"; continue; }
            T.ncols = 1; T.nfilas = 0; T.siguiente = 1; pool_len = 0;
            b_cpy(T.nombre, argv_bd[1], sizeof(T.nombre));
            b_cpy(T.col[0].nombre, "id", 3); T.col[0].tipo = T_NUMERO;
            const char *e = 0;
            for (int i = 2; i < argc && !e; i++) {
                char *s = argv_bd[i], *dos = s;
                while (*dos && *dos != ':') dos++;
                uint8_t tipo = T_TEXTO;
                if (*dos) { *dos++ = '\0'; if (dos[0] == 'n') tipo = T_NUMERO; }
                if (!nombre_ok(s)) e = "Nombre de columna no válido (letras, números y _)";
                else if (bd_columna(s) >= 0) e = "Hay dos columnas con el mismo nombre";
                else { b_cpy(T.col[T.ncols].nombre, s, BD_MAX_NOMBRE + 1); T.col[T.ncols].tipo = tipo; T.ncols++; }
            }
            if (!e) e = bd_guardar();
            aviso = e ? e : "Tabla creada. Ábrela con Enter y pulsa A para agregar filas.";
        }
    }
}

/* ======================================================================
 *  Mejoras 7 + 8: la tabla como página web
 *  El servidor web (en segundo plano) publica /bd/notas.tabla como una
 *  tabla HTML: la escuela puede ver las notas desde el navegador.
 * ====================================================================== */
static int h_pos, h_max;
static char *h_out;

static void h_add(const char *s) {
    while (*s && h_pos < h_max - 1) h_out[h_pos++] = *s++;
}

static void h_add_dato(const char *s) {      /* escapa < > & " */
    for (; *s; s++) {
        if (*s == '<') h_add("&lt;");
        else if (*s == '>') h_add("&gt;");
        else if (*s == '&') h_add("&amp;");
        else if (*s == '"') h_add("&quot;");
        else if (h_pos < h_max - 1) h_out[h_pos++] = *s;
    }
}

static int bd_a_html_real(const char *archivo, char *out, int max);

int bd_a_html(const char *archivo, char *out, int max) {
    SECCION_CRITICA;
    int pool_antes = pool_len;
    tp = &t_web; texto = texto_web;
    int n = bd_a_html_real(archivo, out, max);
    tp = &t_usuario; texto = texto_usuario;
    pool_len = pool_antes;
    return n;
}

static int bd_a_html_real(const char *archivo, char *out, int max) {
    char tabla[BD_MAX_NOMBRE + 1];
    int l = b_len(archivo), le = b_len(BD_EXT);
    if (l <= le || l - le > BD_MAX_NOMBRE) return -1;
    b_cpy(tabla, archivo, l - le + 1);
    if (bd_cargar(tabla)) return -1;
    h_out = out; h_pos = 0; h_max = max;
    h_add("<!DOCTYPE html><html lang=\"es\"><head><meta charset=\"utf-8\">"
          "<meta name=\"viewport\" content=\"width=device-width, initial-scale=1\"><title>");
    h_add(tabla);
    h_add(" - Base de datos de ArgosOS</title><style>"
          "body{font-family:sans-serif;background:#f3f6fb;color:#1b2a41;margin:2em}"
          "table{border-collapse:collapse;background:#fff;box-shadow:0 2px 8px #0002}"
          "th{background:#1b3a5f;color:#fff}th,td{padding:.45em .9em;border-bottom:1px solid #dde}"
          "td.n{text-align:right}tr:nth-child(even) td{background:#f7f9fc}"
          "small{color:#667}</style></head><body><h1>Tabla: ");
    h_add(tabla);
    h_add("</h1><table><tr>");
    for (int c = 0; c < T.ncols; c++) { h_add("<th>"); h_add_dato(T.col[c].nombre); h_add("</th>"); }
    h_add("</tr>");
    for (int f = 0; f < T.nfilas && h_pos < h_max - 200; f++) {
        h_add("<tr>");
        for (int c = 0; c < T.ncols; c++) {
            h_add(T.col[c].tipo == T_NUMERO ? "<td class=\"n\">" : "<td>");
            h_add_dato(T.celda[f][c]);
            h_add("</td>");
        }
        h_add("</tr>");
    }
    h_add("</table><p><small>");
    char num[12];
    u32_txt((uint32_t)T.nfilas, num);
    h_add(num);
    h_add(" fila(s). Publicado por el servidor web de ArgosOS desde /bd (Mejoras 7 y 8)."
          " Actualiza con F5 para ver los cambios.</small></p></body></html>");
    out[h_pos] = '\0';
    return h_pos;
}
