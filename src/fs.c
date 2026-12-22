#include "fs.h"
#include "multitarea.h"
#include "ata.h"
#include "teclado.h"
#include "audit.h"
#include "reloj.h"
#include "deshacer.h"

#define FS_VERSION_V2    2
#define FS_VERSION_V3    3   /* Mejora 6: + FAT y bloques encadenados */
#define FS_MAX_NODOS_V1  64
#define FS_MAX_DATOS_V1  1024
#define PREFS_MAGIC      0xA5

typedef struct {
    char     firma[8];
    uint32_t version;
    uint32_t total_nodos;
    uint32_t checksum;
    uint32_t max_datos;
    uint8_t  pref_kbd;
    int8_t   pref_tz;
    uint8_t  pref_tema;
    uint8_t  pref_validas;
    /* Mejora 6 (v3): dónde están la FAT y los bloques */
    uint32_t num_bloques;
    uint32_t tam_bloque;
    uint32_t lba_fat;
    uint32_t lba_bloques;
    uint32_t checksum_bloques;
    /* Mejora 13: un bit por usuario que ya vio el tutorial de bienvenida.
     * Los discos v3 anteriores tienen aquí un 0 (el sector se llenaba con
     * ceros), así que a cada usuario le aparece una vez. */
    uint8_t  tutorial_visto;
} superbloque_t;

typedef struct {
    uint8_t  tipo;
    int16_t  padre;
    uint32_t tam;
    uint16_t permisos;
    char     nombre[MAX_NOMBRE];
    char     datos[FS_MAX_DATOS_V1];
} nodo_v1_t;

static nodo_t   nodos[MAX_NODOS];
static int16_t  dir_actual = -1;
static int      rol_actual = ROL_ADMIN;
static int      fs_dirty = 0;
static int      fs_disco_st = -1;
static int      fs_migrado_v1 = 0;
static uint32_t checksum_disco = 0;
static uint32_t checksum_bloques_disco = 0;   /* Mejora 6 */
static uint8_t  pref_kbd_mem = 0;
static int8_t   pref_tz_mem = 0;
static uint8_t  pref_tema_mem = 0;
static int      prefs_cargadas = 0;
static uint8_t  tutorial_mask_mem = 0;   /* Mejora 13 */
/* =====================================================================
 * Mejora 3 (Clase 10: bit D "sucio" de la tabla de páginas / Clase 12:
 * sistemas de archivos).
 *
 * En la memoria virtual, el bit D (dirty) dice si una página se escribió:
 * solo las páginas sucias se copian al disco antes de sacarlas de la RAM.
 * Aquí se aplica la misma idea a TIC340FS: cada nodo tiene su "bit sucio".
 * Al guardar solo se escriben los sectores de los nodos modificados,
 * en vez de los ~1000 sectores de la tabla completa.
 *
 * Además hay AUTOGUARDADO: mientras el sistema espera una tecla, si hay
 * cambios sin guardar y pasó el intervalo, se guardan solos.
 * ===================================================================== */
static uint8_t  nodo_sucio[MAX_NODOS];      /* 1 = cambió desde el último guardado */
static uint32_t ult_nodos_escritos   = 0;   /* estadísticas del último guardado */
static uint32_t ult_sectores_escritos = 0;
static uint32_t ult_bloques_escritos = 0;   /* Mejora 6 */
static int      autoguardado_on  = 1;       /* activado por defecto */
static uint32_t autoguardado_seg = 60;      /* intervalo en segundos */
static uint32_t t_ultimo_guardado = 0;      /* uptime (s) del último guardado */
static uint32_t autoguardados_total = 0;
static int      autoguardado_error = 0;     /* 1 = falló: no reintentar solo */

static void marcar_sucio(int i) {
    if (i >= 0 && i < MAX_NODOS) nodo_sucio[i] = 1;
    fs_dirty = 1;
}

static char     edit_buf[MAX_ARCHIVO];
static uint8_t  sec_buf[512];

/* =====================================================================
 * Mejora 6 (Clase 12: "Bloques: FAT vs inodo").
 *
 * Antes cada archivo vivía entero dentro de su nodo: datos[4096], así que
 * nada podía pasar de 4 KB. Ahora un archivo se guarda así:
 *
 *   nodo (como antes)          bloques de 512 B encadenados con la FAT
 *   +------------------+       +-----+     +-----+     +-----+
 *   | primeros 4095 B  | ----> |  5  | --> |  8  | --> |  9  | --> FIN
 *   +------------------+       +-----+     +-----+     +-----+
 *   primer_bloque[nodo] = 5    FAT[5] = 8, FAT[8] = 9, FAT[9] = FIN
 *
 * Es la "FAT: una tabla con la cadena" de la clase. Igual que en la
 * paginación, los bloques son de tamaño fijo y el último puede quedar a
 * medias (fragmentación interna).
 *
 * Los discos viejos (v2) se siguen leyendo igual: su tabla de nodos no
 * cambia de forma. Al guardar por primera vez se escriben también la FAT
 * y los bloques, y el superbloque pasa a la versión 3.
 * ===================================================================== */
#define FAT_LIBRE       0xFFFFu   /* bloque sin usar */
#define FAT_FIN         0xFFFEu   /* último bloque de una cadena */
#define SIN_BLOQUE      0xFFFFu   /* el archivo no usa bloques extra */

static uint16_t fat[FS_NUM_BLOQUES];               /* FAT[b] = siguiente bloque */
static uint16_t primer_bloque[MAX_NODOS];          /* inicio de la cadena de cada nodo */
static uint8_t  bloques[FS_NUM_BLOQUES][FS_BLOQUE];
static uint8_t  bloque_sucio[FS_NUM_BLOQUES];      /* bit sucio, como en Mejora 3 */
static int      fat_sucia = 0;

/* En el disco: LBA 1 superbloque, LBA 2.. nodos, luego FAT y bloques */
#define LBA_NODOS       2u
#define TAM_NODOS_BASE  ((uint32_t)(sizeof(nodo_t) * NODOS_BASE))
#define TAM_PRIMER_BASE ((uint32_t)(sizeof(uint16_t) * NODOS_BASE))
#define SECTORES_NODOS  ((TAM_NODOS_BASE + 511u) / 512u)
#define LBA_FAT         1040u
#define SECTORES_FAT    ((uint32_t)((TAM_PRIMER_BASE + sizeof(fat) + 511u) / 512u))
#define LBA_BLOQUES     (LBA_FAT + 8u)
_Static_assert(LBA_NODOS + (sizeof(nodo_t) * NODOS_BASE + 511u) / 512u <= LBA_FAT,
               "La tabla de nodos invade la zona de la FAT");
_Static_assert((sizeof(uint16_t) * (NODOS_BASE + FS_NUM_BLOQUES) + 511u) / 512u <= 8u,
               "La FAT no cabe en sus 8 sectores");

/* =====================================================================
 * Mejora 14 (Clase 12: tabla de nodos y superbloque): de 128 a 512
 * archivos y carpetas sin perder lo guardado.
 *
 * La tabla de 128 nodos termina justo antes de la FAT, así que no puede
 * crecer en su lugar: mover la FAT y los bloques dejaría ilegibles los
 * discos que ya existen. La solución es una SEGUNDA tabla al final:
 *
 *  LBA 1     2..1036         1040..1044  1048..2071   2080..2082   2088..5543
 *  +-------+---------------+-----------+------------+------------+-----------------+
 *  | super | nodos 0..127  |    FAT    |  bloques   | cabecera   | nodos 128..511  |
 *  +-------+---------------+-----------+------------+------------+-----------------+
 *   \______ igual que en los discos anteriores _____/ \______ Mejora 14 __________/
 *
 * La cabecera de la segunda tabla funciona como otro superbloque: tiene su
 * firma, su suma de control y un MAPA DE BITS con un bit por nodo (1 = en
 * uso). Gracias al mapa solo se leen y se escriben los nodos ocupados.
 *
 *  - Disco anterior: no tiene la firma, así que la zona nueva empieza vacía.
 *  - ISO anterior con un disco nuevo: ve sus 128 nodos de siempre y no toca
 *    la zona nueva; al volver a esta versión, los nodos extra reaparecen.
 *    Ojo: si la ISO anterior guarda, libera los bloques que no conoce, y
 *    los archivos extra de más de 4 KB quedan cortados en 4 KB.
 * ===================================================================== */
#define LBA_EXTRA         2080u                    /* cabecera (1) + primer_bloque extra (2) */
#define SECTORES_CAB_EXTRA 3u
#define LBA_NODOS_EXTRA   (LBA_EXTRA + 8u)
#define SECT_POR_NODO     ((uint32_t)((sizeof(nodo_t) + 511u) / 512u))   /* 9 sectores */
#define TAM_PRIMER_EXTRA  ((uint32_t)(sizeof(uint16_t) * NODOS_EXTRA))
#define MAPA_EXTRA_BYTES  (NODOS_EXTRA / 8)

typedef struct {
    char     firma[8];                  /* "TIC340EX" */
    uint32_t num_nodos;                 /* 384 */
    uint32_t tam_nodo;                  /* sizeof(nodo_t) */
    uint32_t checksum;                  /* suma de los nodos extra en uso */
    uint8_t  mapa[MAPA_EXTRA_BYTES];    /* bit k = nodo 128 + k en uso */
} cab_extra_t;

_Static_assert(LBA_BLOQUES + FS_NUM_BLOQUES <= LBA_EXTRA, "Los bloques invaden la segunda tabla");
_Static_assert(sizeof(cab_extra_t) <= 512, "La cabecera extra no cabe en un sector");
_Static_assert(NODOS_EXTRA % 8 == 0 && sizeof(uint16_t) * NODOS_EXTRA <= 1024,
               "primer_bloque extra no cabe en 2 sectores");

static void fat_vaciar(void) {
    for (int b = 0; b < FS_NUM_BLOQUES; b++) { fat[b] = FAT_LIBRE; bloque_sucio[b] = 0; }
    for (int i = 0; i < MAX_NODOS; i++) primer_bloque[i] = SIN_BLOQUE;
    fat_sucia = 0;
}

int fs_bloques_libres(void) {
    SECCION_CRITICA;
    int n = 0;
    for (int b = 0; b < FS_NUM_BLOQUES; b++) if (fat[b] == FAT_LIBRE) n++;
    return n;
}

/* Cuántos bloques usa la cadena de un nodo (recorriendo la FAT) */
static int bloques_de(int i) {
    int n = 0;
    uint16_t b = primer_bloque[i];
    while (b != SIN_BLOQUE && b < FS_NUM_BLOQUES && n <= FS_NUM_BLOQUES) {
        n++;
        if (fat[b] == FAT_FIN) break;
        b = fat[b];
    }
    return n;
}

/* Bloques necesarios para un archivo de 'tam' bytes */
static int bloques_para(uint32_t tam) {
    if (tam <= FS_EN_NODO) return 0;
    return (int)((tam - FS_EN_NODO + FS_BLOQUE - 1u) / FS_BLOQUE);
}

/* Devuelve la cadena de un nodo a la lista de bloques libres */
static void liberar_cadena(int i) {
    uint16_t b = primer_bloque[i];
    int guarda = 0;
    while (b != SIN_BLOQUE && b < FS_NUM_BLOQUES && guarda++ <= FS_NUM_BLOQUES) {
        uint16_t sig = fat[b];
        fat[b] = FAT_LIBRE;
        bloque_sucio[b] = 1;
        if (sig == FAT_FIN) break;
        b = sig;
    }
    if (primer_bloque[i] != SIN_BLOQUE) fat_sucia = 1;
    primer_bloque[i] = SIN_BLOQUE;
}

/* Borra un nodo y libera sus bloques */
static void liberar_nodo(int i) {
    liberar_cadena(i);
    nodos[i].tipo = NODO_LIBRE;
    nodos[i].padre = -1;
    nodos[i].tam = 0;
    marcar_sucio(i);
}

/* Lee 'max' bytes del archivo i desde la posición 'desde'. No pone '\0'. */
static int leer_contenido(int i, uint32_t desde, char *out, int max) {
    uint32_t tam = nodos[i].tam;
    int n = 0;
    if (max <= 0 || desde >= tam) return 0;
    /* 1) parte que está dentro del nodo */
    while (desde < FS_EN_NODO && desde < tam && n < max) out[n++] = nodos[i].datos[desde++];
    if (n >= max || desde >= tam) return n;
    /* 2) saltar los bloques anteriores a 'desde' siguiendo la cadena */
    uint32_t pos = desde - FS_EN_NODO;
    uint16_t b = primer_bloque[i];
    for (uint32_t k = pos / FS_BLOQUE; k > 0 && b < FS_NUM_BLOQUES; k--)
        b = (fat[b] == FAT_FIN) ? SIN_BLOQUE : fat[b];
    uint32_t off = pos % FS_BLOQUE;
    /* 3) copiar bloque por bloque */
    while (b < FS_NUM_BLOQUES && desde < tam && n < max) {
        out[n++] = (char)bloques[b][off++];
        desde++;
        if (off == FS_BLOQUE) {
            off = 0;
            b = (fat[b] == FAT_FIN) ? SIN_BLOQUE : fat[b];
        }
    }
    return n;
}

/* Copia todo el archivo en 'out' (máx. max-1 bytes) y añade '\0' */
static int leer_todo(int i, char *out, int max) {
    if (max <= 0) return 0;
    int n = leer_contenido(i, 0, out, max - 1);
    out[n] = '\0';
    return n;
}

/* Guarda 'len' bytes como el nuevo contenido del archivo i.
 * Devuelve 0, o -1 si no hay bloques libres (el archivo no cambia). */
static int escribir_contenido(int i, const char *src, uint32_t len, const char **err_out) {
    if (len > MAX_ARCHIVO - 1u) {
        if (err_out) *err_out = "El archivo pasa de 32 KB";
        return -1;
    }
    int hacen_falta = bloques_para(len);
    if (hacen_falta > fs_bloques_libres() + bloques_de(i)) {
        if (err_out) *err_out = "Disco lleno: no quedan bloques libres";
        return -1;
    }
    liberar_cadena(i);

    uint32_t k = 0;
    while (k < len && k < FS_EN_NODO) { nodos[i].datos[k] = src[k]; k++; }
    nodos[i].datos[k] = '\0';

    uint16_t anterior = SIN_BLOQUE;
    int b = 0;
    while (k < len) {
        while (b < FS_NUM_BLOQUES && fat[b] != FAT_LIBRE) b++;   /* primer bloque libre */
        if (b >= FS_NUM_BLOQUES) break;                          /* no pasa: se contó antes */
        if (anterior == SIN_BLOQUE) primer_bloque[i] = (uint16_t)b;
        else fat[anterior] = (uint16_t)b;
        fat[b] = FAT_FIN;
        for (int o = 0; o < FS_BLOQUE; o++) bloques[b][o] = (k < len) ? (uint8_t)src[k++] : 0;
        bloque_sucio[b] = 1;
        anterior = (uint16_t)b;
    }
    if (hacen_falta > 0) fat_sucia = 1;
    nodos[i].tam = len;
    marcar_sucio(i);
    return 0;
}

/* ¿El contenido del archivo i es igual a buf? (para saber si hay cambios) */
static int contenido_igual(int i, const char *buf, int len) {
    if ((uint32_t)len != nodos[i].tam) return 0;
    char trozo[256];
    for (int pos = 0; pos < len; ) {
        int n = leer_contenido(i, (uint32_t)pos, trozo, sizeof(trozo));
        if (n <= 0) return 0;
        for (int k = 0; k < n; k++) if (trozo[k] != buf[pos + k]) return 0;
        pos += n;
    }
    return 1;
}

/* Búsqueda sin distinguir mayúsculas dentro de todo el archivo */
static char busq_buf[MAX_ARCHIVO];
static int contiene_ci(const char *texto, const char *patron);
static int archivo_contiene(int i, const char *patron) {
    leer_todo(i, busq_buf, sizeof(busq_buf));
    return contiene_ci(busq_buf, patron);
}

/* Pone un texto como contenido de un archivo. Si el nodo se acababa de
 * crear y no hay espacio, se borra para no dejar un archivo a medias. */
static int poner_texto(int i, int era_nuevo, const char *texto, const char **err_out) {
    uint32_t len = 0;
    while (texto[len] && len < MAX_ARCHIVO - 1u) len++;
    if (escribir_contenido(i, texto, len, err_out) != 0) {
        if (era_nuevo) liberar_nodo(i);
        return -1;
    }
    return 0;
}

extern void kprint(const char *str);
extern void kputc(char c);
extern void kset_color(uint8_t c);
extern void kprint_dec(uint32_t v);
extern void kprint_pad(const char *s, int ancho);
extern void kclear(void);
extern void krender_editor_doc(const char *nombre, const char *buf, int len, int cur,
                               int sel_a, int sel_b, int max_bytes, int modificado,
                               int *scroll_row, const char *estado_msg);
extern void kvga_texto_en(int x, int y, uint8_t color, const char *s);
extern void kset_cursor(int x, int y);
extern int kconfirmar_guardar(const char *nombre);
extern const char *kernel_usuario_corto(void);

static int slen(const char *s) {
    int n = 0;
    while (s[n]) n++;
    return n;
}

static int scmp(const char *a, const char *b) {
    while (*a && (*a == *b)) { a++; b++; }
    return *(const unsigned char *)a - *(const unsigned char *)b;
}

static void scpy(char *d, const char *s, int max) {
    int i = 0;
    while (i < max - 1 && s[i]) { d[i] = s[i]; i++; }
    d[i] = '\0';
}

static char a_minuscula(char c) {
    uint8_t u = (uint8_t)c;
    if (u >= 'A' && u <= 'Z') return (char)(u + ('a' - 'A'));
    if (u == 0xA5) return (char)0xA4; /* Ñ -> ñ */
    if (u == 0x9B) return (char)0xA0; /* Á -> á */
    if (u == 0x90) return (char)0x82; /* É -> é */
    if (u == 0x9C) return (char)0xA1; /* Í -> í */
    if (u == 0x9D) return (char)0xA2; /* Ó -> ó */
    if (u == 0x9E) return (char)0xA3; /* Ú -> ú */
    if (u == 0x9A) return (char)0x81; /* Ü -> ü */
    return c;
}

static int empieza_con(const char *str, const char *pre) {
    while (*pre) {
        if (*str++ != *pre++) return 0;
    }
    return 1;
}

static int contiene_ci(const char *texto, const char *patron) {
    if (!patron[0]) return 1;
    for (int i = 0; texto[i]; i++) {
        int j = 0;
        while (patron[j] && texto[i + j] &&
               a_minuscula(texto[i + j]) == a_minuscula(patron[j])) {
            j++;
        }
        if (patron[j] == '\0') return 1;
    }
    return 0;
}

static uint32_t calc_checksum(void) {
    uint32_t sum = 0;
    const uint8_t *p = (const uint8_t *)nodos;
    for (uint32_t i = 0; i < TAM_NODOS_BASE; i++) {
        sum = (sum * 31) + p[i];
    }
    return sum;
}

/* Mejora 14: suma de control de la segunda tabla (solo los nodos en uso) */
static uint32_t calc_checksum_extra(void) {
    uint32_t sum = 0;
    for (int i = NODOS_BASE; i < MAX_NODOS; i++) {
        if (nodos[i].tipo == NODO_LIBRE) continue;
        const uint8_t *p = (const uint8_t *)&nodos[i];
        sum = (sum * 31) + (uint32_t)i;
        sum = (sum * 31) + primer_bloque[i];
        for (uint32_t k = 0; k < sizeof(nodo_t); k++) sum = (sum * 31) + p[k];
    }
    return sum;
}

/* Mejora 6: suma de control de la FAT y de los bloques usados */
static uint32_t calc_checksum_bloques(void) {
    uint32_t sum = 0;
    const uint8_t *p = (const uint8_t *)primer_bloque;
    for (uint32_t i = 0; i < TAM_PRIMER_BASE; i++) sum = (sum * 31) + p[i];
    p = (const uint8_t *)fat;
    for (uint32_t i = 0; i < sizeof(fat); i++) sum = (sum * 31) + p[i];
    for (int b = 0; b < FS_NUM_BLOQUES; b++) {
        if (fat[b] == FAT_LIBRE) continue;          /* los libres no importan */
        for (int k = 0; k < FS_BLOQUE; k++) sum = (sum * 31) + bloques[b][k];
    }
    return sum;
}

static void imprimir_permisos(uint8_t tipo, uint16_t p) {
    kputc(tipo == NODO_DIR ? 'd' : '-');
    kputc((p & 0400) ? 'r' : '-');
    kputc((p & 0200) ? 'w' : '-');
    kputc((p & 0100) ? 'x' : '-');
    kputc((p & 0040) ? 'r' : '-');
    kputc((p & 0020) ? 'w' : '-');
    kputc((p & 0010) ? 'x' : '-');
    kputc((p & 0004) ? 'r' : '-');
    kputc((p & 0002) ? 'w' : '-');
    kputc((p & 0001) ? 'x' : '-');
}

static void imprimir_octal(uint16_t p) {
    kputc('0');
    kputc((char)('0' + ((p >> 6) & 7)));
    kputc((char)('0' + ((p >> 3) & 7)));
    kputc((char)('0' + (p & 7)));
}

static int dir_permiso(uint16_t bit) {
    if (dir_actual == -1) return 1;
    return (nodos[dir_actual].permisos & bit) != 0;
}

static int puede_escribir_rol(void) {
    if (rol_actual == ROL_INVITADO) {
        audit_registrar(LOG_ALERT, kernel_usuario_corto(), "DENEGADO", "Invitado intento escribir en FS");
        kprint("Permiso denegado: el invitado solo tiene permisos de lectura.\n");
        return 0;
    }
    return 1;
}

static int puede_eliminar_rol(const char *tipo_txt) {
    if (rol_actual == ROL_INVITADO) {
        audit_registrar(LOG_ALERT, kernel_usuario_corto(), "DENEGADO", "Invitado intento eliminar");
        kprint("Permiso denegado: el invitado solo tiene permisos de lectura.\n");
        return 0;
    }
    if (rol_actual == ROL_USUARIO) {
        audit_registrar(LOG_ALERT, kernel_usuario_corto(), "DENEGADO", "Usuario comun intento eliminar");
        kprint("Permiso denegado: el usuario común no tiene permiso para eliminar ");
        kprint(tipo_txt);
        kprint(".\n");
        return 0;
    }
    return 1;
}

static int fs_cargar_v1_migrado(uint32_t esperada) {
    uint32_t total_v1 = (uint32_t)(FS_MAX_NODOS_V1 * sizeof(nodo_v1_t));
    uint32_t sec_actual = 0xFFFFFFFFu;
    uint32_t sum = 0;
    uint32_t byte_pos = 0;
    nodo_v1_t tmp;

    for (int i = 0; i < FS_MAX_NODOS_V1; i++) {
        uint8_t *dst = (uint8_t *)&tmp;
        for (uint32_t k = 0; k < sizeof(nodo_v1_t); k++) {
            uint32_t s = byte_pos / 512u;
            uint32_t off = byte_pos % 512u;
            if (s != sec_actual) {
                if (ata_read_sector(2u + s, sec_buf) != 0) return -1;
                sec_actual = s;
            }
            uint8_t val = sec_buf[off];
            dst[k] = val;
            sum = (sum * 31u) + val;
            byte_pos++;
        }
        if (tmp.tipo != NODO_LIBRE) {
            nodos[i].tipo = tmp.tipo;
            nodos[i].padre = tmp.padre;
            nodos[i].permisos = tmp.permisos;
            scpy(nodos[i].nombre, tmp.nombre, MAX_NOMBRE);
            if (tmp.tipo == NODO_ARCH) {
                scpy(nodos[i].datos, tmp.datos, MAX_DATOS);
                nodos[i].tam = (uint32_t)slen(nodos[i].datos);
            } else {
                nodos[i].datos[0] = '\0';
                nodos[i].tam = 0;
            }
        }
    }
    (void)total_v1;
    if (sum != esperada) {
        for (int i = 0; i < MAX_NODOS; i++) nodos[i].tipo = NODO_LIBRE;
        return -1;
    }
    fs_migrado_v1 = 1;
    return 0;
}

/* =====================================================================
 * Depuración: revisión de la tabla de nodos al cargarla del disco
 * (Clase 12: consistencia del sistema de archivos, como un "fsck").
 *
 * Si el equipo se apaga a mitad de un guardado, el disco puede quedar
 * con parte de los nodos nuevos y parte de los viejos. Antes eso se
 * detectaba por la suma de control y se borraba TODO. Ahora se revisa
 * cada nodo y se corrige lo que podría colgar o romper el sistema:
 *   - tipo desconocido            -> nodo libre
 *   - nombre vacío o sin '\0'      -> nodo libre / se corta el nombre
 *   - datos sin '\0' o tam erróneo -> se corta y se recalcula tam
 *   - padre inexistente o ciclo   -> el elemento pasa a la raíz
 * Devuelve cuántos nodos tuvo que corregir.
 * ===================================================================== */
static int fs_nodos_reparados = 0;

static int fs_sanear_nodos(void) {
    int corregidos = 0;
    for (int i = 0; i < MAX_NODOS; i++) {
        nodo_t *n = &nodos[i];
        if (n->tipo == NODO_LIBRE) continue;
        int malo = 0;
        if (n->tipo != NODO_ARCH && n->tipo != NODO_DIR) {
            n->tipo = NODO_LIBRE;
            n->padre = -1;
            corregidos++;
            continue;
        }
        if (n->nombre[MAX_NOMBRE - 1] != '\0') { n->nombre[MAX_NOMBRE - 1] = '\0'; malo = 1; }
        if (n->nombre[0] == '\0') {
            n->tipo = NODO_LIBRE;
            n->padre = -1;
            corregidos++;
            continue;
        }
        if (n->tipo == NODO_ARCH) {
            if (n->datos[MAX_DATOS - 1] != '\0') { n->datos[MAX_DATOS - 1] = '\0'; malo = 1; }
            uint32_t largo = (uint32_t)slen(n->datos);
            /* Con bloques encadenados, el tamaño se revisa más abajo */
            if (primer_bloque[i] == SIN_BLOQUE && n->tam != largo) { n->tam = largo; malo = 1; }
        } else if (n->tam != 0) {
            n->tam = 0;
            malo = 1;
        }
        if (malo) corregidos++;
    }
    /* Segunda pasada: padres válidos y sin ciclos (a -> b -> a). */
    for (int i = 0; i < MAX_NODOS; i++) {
        if (nodos[i].tipo == NODO_LIBRE) continue;
        int16_t p = nodos[i].padre;
        int ok = 1;
        int pasos = 0;
        while (p != -1) {
            if (p < -1 || p >= MAX_NODOS || nodos[p].tipo != NODO_DIR || p == i || ++pasos > MAX_NODOS) {
                ok = 0;
                break;
            }
            p = nodos[p].padre;
        }
        if (!ok) {
            nodos[i].padre = -1;
            corregidos++;
        }
    }
    /* Tercera pasada (Mejora 6): revisar las cadenas de la FAT.
     * Cada bloque debe pertenecer a UN solo archivo, la cadena debe
     * terminar en FIN y su largo debe cuadrar con el tamaño del archivo. */
    static uint8_t visto[FS_NUM_BLOQUES];
    for (int b = 0; b < FS_NUM_BLOQUES; b++) visto[b] = 0;
    for (int i = 0; i < MAX_NODOS; i++) {
        if (primer_bloque[i] == SIN_BLOQUE) continue;
        nodo_t *n = &nodos[i];
        if (n->tipo != NODO_ARCH || slen(n->datos) < FS_EN_NODO) {
            primer_bloque[i] = SIN_BLOQUE;                 /* cadena que no le toca */
            if (n->tipo == NODO_ARCH) n->tam = (uint32_t)slen(n->datos);
            corregidos++;
            continue;
        }
        int cuenta = 0, malo = 0;
        uint16_t b = primer_bloque[i], previo = SIN_BLOQUE;
        while (1) {
            if (b >= FS_NUM_BLOQUES || visto[b] || fat[b] == FAT_LIBRE) {
                /* cadena rota: se corta en el último bloque bueno */
                if (previo == SIN_BLOQUE) primer_bloque[i] = SIN_BLOQUE;
                else fat[previo] = FAT_FIN;
                malo = 1;
                break;
            }
            visto[b] = 1;
            cuenta++;
            if (fat[b] == FAT_FIN) break;
            previo = b;
            b = fat[b];
        }
        uint32_t maximo = FS_EN_NODO + (uint32_t)cuenta * FS_BLOQUE;
        if (n->tam > maximo) { n->tam = maximo; malo = 1; }
        if (n->tam < FS_EN_NODO) { n->tam = FS_EN_NODO; malo = 1; }
        /* Si sobran bloques al final de la cadena, se sueltan */
        int necesarios = bloques_para(n->tam);
        if (cuenta > necesarios) {
            uint16_t c = primer_bloque[i];
            for (int k = 1; k < necesarios; k++) c = fat[c];
            uint16_t resto = (necesarios == 0) ? primer_bloque[i] : fat[c];
            if (necesarios == 0) primer_bloque[i] = SIN_BLOQUE; else fat[c] = FAT_FIN;
            while (resto < FS_NUM_BLOQUES) {
                uint16_t sig = fat[resto];
                visto[resto] = 0;
                fat[resto] = FAT_LIBRE;
                resto = (sig == FAT_FIN) ? SIN_BLOQUE : sig;
            }
            malo = 1;
        }
        if (malo) corregidos++;
    }
    /* Bloques marcados como usados que ningún archivo apunta: se liberan */
    for (int b = 0; b < FS_NUM_BLOQUES; b++) {
        if (fat[b] != FAT_LIBRE && !visto[b]) { fat[b] = FAT_LIBRE; corregidos++; }
    }
    return corregidos;
}

int fs_nodos_reparados_al_cargar(void) {
    return fs_nodos_reparados;
}

static int fs_es_v2 = 0;   /* Mejora 6: el disco aún no tiene FAT */

/* Mejora 14: lee la segunda tabla (nodos 128..511).
 * 0 = leída (o el disco es anterior y no la tiene), 1 = la suma de control
 * no coincide (se conserva y se revisa), -1 = error de lectura. */
static int cargar_nodos_extra(void) {
    static cab_extra_t cab;
    if (ata_read_sector(LBA_EXTRA, sec_buf) != 0) return 0;    /* disco más corto: sin zona nueva */
    cab = *(const cab_extra_t *)sec_buf;
    const char *magic = "TIC340EX";
    for (int i = 0; i < 8; i++) if (cab.firma[i] != magic[i]) return 0;
    if (cab.num_nodos != NODOS_EXTRA || cab.tam_nodo != sizeof(nodo_t)) return 0;

    uint8_t *pb = (uint8_t *)&primer_bloque[NODOS_BASE];
    for (uint32_t pos = 0; pos < TAM_PRIMER_EXTRA; pos++) {
        if (pos % 512u == 0 && ata_read_sector(LBA_EXTRA + 1u + pos / 512u, sec_buf) != 0) return -1;
        pb[pos] = sec_buf[pos % 512u];
    }
    for (int k = 0; k < NODOS_EXTRA; k++) {
        int i = NODOS_BASE + k;
        if (!(cab.mapa[k / 8] & (1u << (k % 8)))) {            /* bit en 0: nodo libre */
            primer_bloque[i] = SIN_BLOQUE;
            continue;
        }
        uint8_t *dst = (uint8_t *)&nodos[i];
        for (uint32_t s = 0; s < SECT_POR_NODO; s++) {
            if (ata_read_sector(LBA_NODOS_EXTRA + (uint32_t)k * SECT_POR_NODO + s, sec_buf) != 0) return -1;
            for (uint32_t b = 0; b < 512u && s * 512u + b < sizeof(nodo_t); b++) dst[s * 512u + b] = sec_buf[b];
        }
    }
    return calc_checksum_extra() == cab.checksum ? 0 : 1;
}

/* Mejora 14: escribe los nodos extra (solo los sucios, o todos los que
 * están en uso si 'todo' = 1) y al final su cabecera con el mapa de bits.
 * Devuelve los sectores escritos, o -1 si falló el disco. */
static int escribir_nodos_extra(int todo, uint32_t *nodos_esc) {
    int escritos = 0, tocado = todo;
    for (int k = 0; k < NODOS_EXTRA; k++) {
        int i = NODOS_BASE + k;
        if (nodo_sucio[i]) tocado = 1;
        if (nodos[i].tipo == NODO_LIBRE) continue;             /* basta con su bit en 0 */
        if (!todo && !nodo_sucio[i]) continue;
        const uint8_t *src = (const uint8_t *)&nodos[i];
        for (uint32_t s = 0; s < SECT_POR_NODO; s++) {
            for (uint32_t b = 0; b < 512u; b++) {
                uint32_t pos = s * 512u + b;
                sec_buf[b] = pos < sizeof(nodo_t) ? src[pos] : 0;
            }
            if (ata_write_sector_raw(LBA_NODOS_EXTRA + (uint32_t)k * SECT_POR_NODO + s, sec_buf) != 0) return -1;
            escritos++;
        }
        (*nodos_esc)++;
    }
    if (!tocado) return 0;                                     /* nada cambió en esta zona */

    const uint8_t *pb = (const uint8_t *)&primer_bloque[NODOS_BASE];
    for (uint32_t s = 0; s < 2u; s++) {
        for (uint32_t b = 0; b < 512u; b++) {
            uint32_t pos = s * 512u + b;
            sec_buf[b] = pos < TAM_PRIMER_EXTRA ? pb[pos] : 0;
        }
        if (ata_write_sector_raw(LBA_EXTRA + 1u + s, sec_buf) != 0) return -1;
    }
    for (int b = 0; b < 512; b++) sec_buf[b] = 0;
    cab_extra_t *cab = (cab_extra_t *)sec_buf;
    const char *magic = "TIC340EX";
    for (int i = 0; i < 8; i++) cab->firma[i] = magic[i];
    cab->num_nodos = NODOS_EXTRA;
    cab->tam_nodo  = sizeof(nodo_t);
    cab->checksum  = calc_checksum_extra();
    for (int k = 0; k < NODOS_EXTRA; k++)
        if (nodos[NODOS_BASE + k].tipo != NODO_LIBRE) cab->mapa[k / 8] |= (uint8_t)(1u << (k % 8));
    if (ata_write_sector_raw(LBA_EXTRA, sec_buf) != 0) return -1;
    return escritos + (int)SECTORES_CAB_EXTRA;
}

static int fs_load(void) {
    fs_migrado_v1 = 0;
    fs_es_v2 = 0;
    prefs_cargadas = 0;
    if (ata_read_sector(1, sec_buf) != 0) return -2;
    superbloque_t *sb = (superbloque_t *)sec_buf;
    const char *magic = "TIC340FS";
    for (int i = 0; i < 8; i++) {
        if (sb->firma[i] != magic[i]) return -1;
    }

    /* Migracion automatica desde TIC340FS v1 (64 nodos, 1 KB) sin perder archivos */
    if (sb->version == 1 && sb->total_nodos == FS_MAX_NODOS_V1) {
        return fs_cargar_v1_migrado(sb->checksum);
    }

    if ((sb->version != FS_VERSION_V2 && sb->version != FS_VERSION_V3) ||
        sb->total_nodos != NODOS_BASE || sb->max_datos != MAX_DATOS) {
        return -1;
    }
    /* Mejora 6: un disco v3 debe tener la FAT donde la buscamos */
    int es_v3 = (sb->version == FS_VERSION_V3);
    if (es_v3 && (sb->num_bloques != FS_NUM_BLOQUES || sb->tam_bloque != FS_BLOQUE ||
                  sb->lba_fat != LBA_FAT || sb->lba_bloques != LBA_BLOQUES)) {
        return -1;
    }
    uint32_t esperada_bloques = sb->checksum_bloques;

    uint32_t esperada = sb->checksum;
    uint8_t p_kbd = sb->pref_kbd;
    int8_t  p_tz  = sb->pref_tz;
    uint8_t p_tem = sb->pref_tema;
    uint8_t p_val = sb->pref_validas;
    uint8_t p_tut = es_v3 ? sb->tutorial_visto : 0;   /* Mejora 13 */

    uint8_t *dest = (uint8_t *)nodos;
    uint32_t total = TAM_NODOS_BASE;
    uint32_t sectores = (total + 511u) / 512u;

    for (uint32_t s = 0; s < sectores; s++) {
        if (ata_read_sector(2u + s, sec_buf) != 0) return -1;
        uint32_t offset = s * 512u;
        uint32_t copiar = (total - offset < 512u) ? (total - offset) : 512u;
        for (uint32_t b = 0; b < copiar; b++) {
            dest[offset + b] = sec_buf[b];
        }
    }

    /* Mejora 6: leer la FAT y solo los bloques que están en uso */
    int bloques_ok = 1;
    if (es_v3) {
        uint8_t *fdest = (uint8_t *)primer_bloque;          /* primer_bloque y luego fat */
        uint32_t ftotal = TAM_PRIMER_BASE + sizeof(fat);
        for (uint32_t s = 0; s < SECTORES_FAT; s++) {
            if (ata_read_sector(LBA_FAT + s, sec_buf) != 0) return -1;
            for (uint32_t b = 0; b < 512u && s * 512u + b < ftotal; b++) {
                uint32_t pos = s * 512u + b;
                if (pos < TAM_PRIMER_BASE) fdest[pos] = sec_buf[b];
                else ((uint8_t *)fat)[pos - TAM_PRIMER_BASE] = sec_buf[b];
            }
        }
        for (int b = 0; b < FS_NUM_BLOQUES; b++) {
            if (fat[b] == FAT_LIBRE) continue;
            if (ata_read_sector(LBA_BLOQUES + (uint32_t)b, bloques[b]) != 0) return -1;
        }
        bloques_ok = (calc_checksum_bloques() == esperada_bloques);
    } else {
        fs_es_v2 = 1;              /* se pasará a v3 en el próximo guardado */
    }

    /* Mejora 14: la segunda tabla se lee después de la FAT, porque sus
     * archivos grandes también usan bloques encadenados. */
    int extra = es_v3 ? cargar_nodos_extra() : 0;
    if (extra < 0) return -1;

    int suma_ok = (calc_checksum() == esperada) && bloques_ok && extra == 0;
    int reparados = fs_sanear_nodos();
    if (!suma_ok) {
        /* Antes: cualquier diferencia en la suma de control borraba TODOS
         * los archivos. Ahora se conservan los nodos (ya revisados por
         * fs_sanear_nodos) y se avisa. El siguiente guardado reescribe
         * la tabla completa y el disco vuelve a quedar consistente. */
        fs_nodos_reparados = reparados;
        return -3;
    }
    if (reparados > 0) {
        fs_nodos_reparados = reparados;
        return -3;
    }

    checksum_disco = esperada;
    checksum_bloques_disco = esperada_bloques;
    tutorial_mask_mem = p_tut;
    if (p_val == PREFS_MAGIC) {
        pref_kbd_mem = (p_kbd <= 2) ? p_kbd : 0;
        pref_tz_mem  = (p_tz >= -12 && p_tz <= 12) ? p_tz : 0;
        pref_tema_mem = (p_tem <= 2) ? p_tem : 0;
        prefs_cargadas = 1;
    }
    return 0;
}

int fs_init(void) {
    SECCION_CRITICA;
    for (int i = 0; i < MAX_NODOS; i++) {
        nodos[i].tipo = NODO_LIBRE;
        nodos[i].padre = -1;
        nodos[i].tam = 0;
        nodos[i].permisos = 0;
    }
    fs_nodos_reparados = 0;
    fat_vaciar();                                            /* Mejora 6 */
    int r = fs_load();
    fs_disco_st = r;
    fs_dirty = (fs_migrado_v1 || r == -3) ? 1 : 0;
    for (int i = 0; i < MAX_NODOS; i++) nodo_sucio[i] = 0;   /* Mejora 3 */
    for (int b = 0; b < FS_NUM_BLOQUES; b++) bloque_sucio[b] = 0;
    fat_sucia = 0;
    if (r != 0 && r != -3) {
        for (int i = 0; i < MAX_NODOS; i++) nodos[i].tipo = NODO_LIBRE;
        fat_vaciar();
    }
    return r;
}

void fs_set_rol(int rol) {
    rol_actual = rol;
}

void fs_reset_dir(void) {
    dir_actual = -1;
}

int fs_hay_cambios(void) {
    return fs_dirty;
}

int fs_estado_disco(void) {
    return fs_disco_st;
}

void fs_contar_nodos(int *usados, int *archivos, int *dirs, uint32_t *bytes) {
    SECCION_CRITICA;
    int u = 0, a = 0, d = 0;
    uint32_t b = 0;
    for (int i = 0; i < MAX_NODOS; i++) {
        if (nodos[i].tipo != NODO_LIBRE) {
            u++;
            if (nodos[i].tipo == NODO_ARCH) {
                a++;
                b += nodos[i].tam;
            } else if (nodos[i].tipo == NODO_DIR) {
                d++;
            }
        }
    }
    if (usados) *usados = u;
    if (archivos) *archivos = a;
    if (dirs) *dirs = d;
    if (bytes) *bytes = b;
}

static int resolver_dir(const char *ruta, int16_t *salida);

static int nombre_valido(const char *nombre) {
    int n = slen(nombre);
    if (n == 0) { kprint("Error: falta el nombre.\n"); return 0; }
    if (n > MAX_NOMBRE - 1) { kprint("Error: el nombre admite hasta 32 caracteres.\n"); return 0; }
    if (scmp(nombre, ".") == 0 || scmp(nombre, "..") == 0) { kprint("Error: nombre reservado.\n"); return 0; }
    for (int i = 0; i < n; i++) {
        if (nombre[i] == '/' || nombre[i] == ' ') {
            kprint("Error: el nombre no puede tener '/' ni espacios.\n");
            return 0;
        }
    }
    return 1;
}

static int eliminar_o_papelera(int i, const char **err);   /* Mejora 10 */

static int nodo_libre(void) {
    for (int i = 0; i < MAX_NODOS; i++)
        if (nodos[i].tipo == NODO_LIBRE) return i;
    return -1;
}

static int buscar(const char *nombre, int16_t padre) {
    for (int i = 0; i < MAX_NODOS; i++)
        if (nodos[i].tipo != NODO_LIBRE && nodos[i].padre == padre && scmp(nodos[i].nombre, nombre) == 0)
            return i;
    return -1;
}

static int es_descendiente(int16_t posible_hijo, int16_t ancestro) {
    int16_t cur = posible_hijo;
    int guarda = 0;
    while (cur != -1 && guarda++ < MAX_NODOS) {
        if (cur == ancestro) return 1;
        cur = nodos[cur].padre;
    }
    return 0;
}

static void pwd_rec(int16_t d) {
    if (d == -1) return;
    pwd_rec(nodos[d].padre);
    kputc('/');
    kprint(nodos[d].nombre);
}

static void imprimir_ruta_nodo(int16_t id) {
    if (id == -1) kputc('/');
    else pwd_rec(id);
}

int fs_listar_candidatos(const char *prefijo, int solo_dirs, int solo_archs, const char *out[], int max_out) {
    SECCION_CRITICA;
    if (!dir_permiso(PERM_R)) return 0;
    int n = 0;
    for (int i = 0; i < MAX_NODOS && n < max_out; i++) {
        if (nodos[i].tipo == NODO_LIBRE || nodos[i].padre != dir_actual) continue;
        if (solo_dirs && nodos[i].tipo != NODO_DIR) continue;
        if (solo_archs && nodos[i].tipo != NODO_ARCH) continue;
        if (empieza_con(nodos[i].nombre, prefijo)) {
            out[n++] = nodos[i].nombre;
        }
    }
    return n;
}

int fs_mkdir(const char *nombre) {
    SECCION_CRITICA;
    if (!puede_escribir_rol()) return -1;
    if (!nombre_valido(nombre)) return -1;
    if (!dir_permiso(PERM_W)) {
        kprint("Permiso denegado: el directorio actual no permite escritura (w).\n");
        return -1;
    }
    if (buscar(nombre, dir_actual) != -1) {
        kprint("Error: ya existe un elemento con ese nombre.\n");
        return -1;
    }
    int i = nodo_libre();
    if (i == -1) { kprint("Error: no quedan nodos libres (máximo " MAX_NODOS_TXT ").\n"); return -1; }
    nodos[i].tipo = NODO_DIR;
    nodos[i].padre = dir_actual;
    nodos[i].tam = 0;
    nodos[i].permisos = 0755;
    scpy(nodos[i].nombre, nombre, MAX_NOMBRE);
    marcar_sucio(i);
    return i;
}

int fs_touch(const char *nombre) {
    SECCION_CRITICA;
    if (!puede_escribir_rol()) return -1;
    if (!nombre_valido(nombre)) return -1;
    if (!dir_permiso(PERM_W)) {
        kprint("Permiso denegado: el directorio actual no permite escritura (w).\n");
        return -1;
    }
    int ex = buscar(nombre, dir_actual);
    if (ex != -1) return ex;
    int i = nodo_libre();
    if (i == -1) { kprint("Error: no quedan nodos libres (máximo " MAX_NODOS_TXT ").\n"); return -1; }
    nodos[i].tipo = NODO_ARCH;
    nodos[i].padre = dir_actual;
    nodos[i].tam = 0;
    nodos[i].permisos = 0644;
    scpy(nodos[i].nombre, nombre, MAX_NOMBRE);
    nodos[i].datos[0] = '\0';
    marcar_sucio(i);
    return i;
}

int fs_write(const char *nombre, const char *contenido) {
    SECCION_CRITICA;
    if (!puede_escribir_rol()) return -1;
    int i = buscar(nombre, dir_actual);
    if (i == -1 || nodos[i].tipo != NODO_ARCH) {
        kprint("Error: el archivo no existe.\n");
        return -1;
    }
    if (!(nodos[i].permisos & PERM_W)) {
        kprint("Permiso denegado: archivo sin permiso de escritura (w).\n");
        return -1;
    }
    const char *err = 0;
    if (escribir_contenido(i, contenido, (uint32_t)slen(contenido), &err) != 0) {
        kprint("Error: "); kprint(err); kprint(".\n");
        return -1;
    }
    return 0;
}

int fs_cat(const char *nombre) {
    SECCION_CRITICA;
    int i = buscar(nombre, dir_actual);
    if (i == -1 || nodos[i].tipo != NODO_ARCH) {
        kprint("Error: archivo no encontrado.\n");
        return -1;
    }
    if (!(nodos[i].permisos & PERM_R)) {
        kprint("Permiso denegado: archivo sin permiso de lectura (r).\n");
        return -1;
    }
    /* Mejora 6: se imprime por trozos (el archivo puede pasar de 4 KB) */
    char trozo[257];
    for (uint32_t pos = 0; pos < nodos[i].tam; ) {
        int n = leer_contenido(i, pos, trozo, 256);
        if (n <= 0) break;
        trozo[n] = '\0';
        kprint(trozo);
        pos += (uint32_t)n;
    }
    kprint("\n");
    return 0;
}

static int edit_inicio_linea(const char *buf, int pos) {
    while (pos > 0 && buf[pos - 1] != '\n') pos--;
    return pos;
}

static int edit_fin_linea(const char *buf, int len, int pos) {
    while (pos < len && buf[pos] != '\n') pos++;
    return pos;
}

static int edit_subir(const char *buf, int pos) {
    int ini = edit_inicio_linea(buf, pos);
    if (ini == 0) return 0;
    int col = pos - ini;
    int prev_fin = ini - 1;
    int prev_ini = edit_inicio_linea(buf, prev_fin);
    int prev_len = prev_fin - prev_ini;
    return prev_ini + (col < prev_len ? col : prev_len);
}

static int edit_bajar(const char *buf, int len, int pos) {
    int ini = edit_inicio_linea(buf, pos);
    int fin = edit_fin_linea(buf, len, pos);
    if (fin >= len) return len;
    int col = pos - ini;
    int next_ini = fin + 1;
    int next_fin = edit_fin_linea(buf, len, next_ini);
    int next_len = next_fin - next_ini;
    return next_ini + (col < next_len ? col : next_len);
}

static void edit_sel_rango(int cur, int sel_ini, int *sa, int *sb) {
    if (sel_ini >= 0 && sel_ini != cur) {
        *sa = (sel_ini < cur) ? sel_ini : cur;
        *sb = (sel_ini < cur) ? cur : sel_ini;
    } else {
        *sa = 0;
        *sb = 0;
    }
}

/* =====================================================================
 * Mejora 15: deshacer, buscar y reemplazar en el editor
 * Los cambios del texto pasan por des_cambiar() (deshacer.c), que los
 * anota en una pila para poder volver atrás con Ctrl+Z.
 * ===================================================================== */
typedef struct {
    const char *nombre;
    int len, cur;         /* tamaño del texto y posición del cursor */
    int sel_ini;          /* inicio de la selección (-1 = no hay) */
    int scroll_row;
} editor_t;

static char edit_trabajo[MAX_ARCHIVO];     /* para pegar y para "reemplazar todas" */
static char edit_patron[41] = "";          /* última búsqueda (la repite F3) */
static char edit_nuevo[41]  = "";          /* último texto de reemplazo */

/* Cambia la selección (o nada, si no hay) por 'n' bytes de 'txt' */
static int edit_poner(editor_t *e, const char *txt, int n, int tipo) {
    int sa = 0, sb = 0;
    edit_sel_rango(e->cur, e->sel_ini, &sa, &sb);
    int pos = (sb > sa) ? sa : e->cur;
    if (des_cambiar(edit_buf, &e->len, MAX_ARCHIVO - 1, pos, sb - sa, txt, n, tipo) != 0) return -1;
    e->cur = pos + n;
    e->sel_ini = -1;
    return 0;
}

/* Posición de 'patron' desde 'desde' (sin distinguir mayúsculas), o -1 */
static int edit_buscar(const editor_t *e, const char *patron, int desde) {
    int lp = slen(patron);
    for (int i = desde; lp > 0 && i + lp <= e->len; i++) {
        int j = 0;
        while (j < lp && a_minuscula(edit_buf[i + j]) == a_minuscula(patron[j])) j++;
        if (j == lp) return i;
    }
    return -1;
}

static void edit_barra(const char *texto) {
    char v[81];
    for (int i = 0; i < 80; i++) v[i] = ' ';
    v[80] = '\0';
    kvga_texto_en(0, 24, 0x1E, v);
    kvga_texto_en(1, 24, 0x1E, texto);
}

/* Pide un texto en la barra de abajo. 1 = Enter, 0 = ESC */
static int edit_pedir(const char *pregunta, const char *ayuda, char *out, int max) {
    int n = slen(out), x = slen(pregunta) + 1;
    while (1) {
        edit_barra(pregunta);
        kvga_texto_en(x, 24, 0x1F, out);
        kvga_texto_en(80 - slen(ayuda), 24, 0x17, ayuda);
        kset_cursor(x + n, 24);
        int k = teclado_getkey();
        if (k == KEY_ESC) return 0;
        if (k == KEY_ENTER) return 1;
        if (k == KEY_BS) { if (n > 0) out[--n] = '\0'; }
        else if (k >= 32 && k < 0x100 && n < max - 1) { out[n++] = (char)k; out[n] = '\0'; }
    }
}

/* Si hay algo seleccionado en una sola línea, se propone como búsqueda */
static void edit_patron_de_seleccion(const editor_t *e) {
    int sa = 0, sb = 0;
    edit_sel_rango(e->cur, e->sel_ini, &sa, &sb);
    if (sb <= sa || sb - sa >= (int)sizeof(edit_patron)) return;
    for (int i = sa; i < sb; i++) if (edit_buf[i] == '\n') return;
    for (int i = sa; i < sb; i++) edit_patron[i - sa] = edit_buf[i];
    edit_patron[sb - sa] = '\0';
}

/* Selecciona la siguiente coincidencia; al llegar al final sigue desde arriba */
static const char *edit_ir_a_siguiente(editor_t *e) {
    if (!edit_patron[0]) return "Primero busca algo con Ctrl+F";
    const char *aviso = "Encontrado. F3: siguiente";
    int p = edit_buscar(e, edit_patron, e->cur);
    if (p < 0) { p = edit_buscar(e, edit_patron, 0); aviso = "Encontrado (volvió a empezar desde arriba)"; }
    if (p < 0) { e->sel_ini = -1; return "No se encontró ese texto"; }
    e->sel_ini = p;
    e->cur = p + slen(edit_patron);
    return aviso;
}

/* Cambia todas las coincidencias desde 'desde'. Se arma el tramo completo
 * aparte y se aplica como UN solo cambio: así un Ctrl+Z las deshace todas.
 * Devuelve cuántas cambió, o -1 si el resultado no cabe en 32 KB. */
static int edit_reemplazar_todas(editor_t *e, int desde) {
    int lp = slen(edit_patron), ln = slen(edit_nuevo);
    int ini = edit_buscar(e, edit_patron, desde), fin = ini, cuantas = 0, o = 0;
    for (int p = ini; p >= 0; p = edit_buscar(e, edit_patron, fin)) {
        if (o + (p - fin) + ln > MAX_ARCHIVO - 1) return -1;
        while (fin < p) edit_trabajo[o++] = edit_buf[fin++];      /* lo que hay entre dos */
        for (int k = 0; k < ln; k++) edit_trabajo[o++] = edit_nuevo[k];
        fin = p + lp;
        cuantas++;
    }
    if (cuantas == 0) return 0;
    if (des_cambiar(edit_buf, &e->len, MAX_ARCHIVO - 1, ini, fin - ini, edit_trabajo, o, DES_OTRO) != 0) return -1;
    e->cur = ini + o;
    return cuantas;
}

/* Ctrl+R: recorre el documento y pregunta en cada coincidencia */
static const char *edit_reemplazar(editor_t *e) {
    static char aviso[52];
    edit_patron_de_seleccion(e);
    if (!edit_pedir("Buscar: ", "Enter: seguir | ESC: cancelar", edit_patron, sizeof(edit_patron)) || !edit_patron[0]) return "";
    if (edit_buscar(e, edit_patron, 0) < 0) return "No se encontró ese texto";
    if (!edit_pedir("Cambiar por: ", "(vacío = quitarlo) Enter", edit_nuevo, sizeof(edit_nuevo))) return "";
    int lp = slen(edit_patron), ln = slen(edit_nuevo);
    int cambiadas = 0, desde = 0;
    while (1) {
        int p = edit_buscar(e, edit_patron, desde);
        if (p < 0) break;
        e->sel_ini = p;
        e->cur = p + lp;
        krender_editor_doc(e->nombre, edit_buf, e->len, e->cur, p, p + lp, MAX_ARCHIVO - 1, 1, &e->scroll_row, "");
        edit_barra("¿Cambiar esta?  S: Sí  |  N: No  |  T: Todas las que faltan  |  ESC: Terminar");
        kset_cursor(16, 24);
        int k = teclado_getkey();
        if (k == KEY_ESC) break;
        if (k == 't' || k == 'T') {
            int n = edit_reemplazar_todas(e, p);
            e->sel_ini = -1;
            if (n < 0) return "No cabe: el archivo pasaría de 32 KB";
            cambiadas += n;
            break;
        }
        if (k == 's' || k == 'S' || k == KEY_ENTER) {
            if (edit_poner(e, edit_nuevo, ln, DES_OTRO) != 0) return "No cabe: el archivo pasaría de 32 KB";
            cambiadas++;
            desde = p + ln;
        } else if (k == 'n' || k == 'N') {
            desde = p + lp;
        }                                               /* otra tecla: vuelve a preguntar */
    }
    e->sel_ini = -1;
    if (cambiadas == 0) return "No se cambió nada";
    int o = 0, d = 1;
    while (cambiadas / d >= 10) d *= 10;
    for (; d > 0; d /= 10) aviso[o++] = (char)('0' + (cambiadas / d) % 10);
    scpy(aviso + o, cambiadas == 1 ? " cambio hecho. Ctrl+Z lo deshace" : " cambios hechos. Ctrl+Z los deshace",
         (int)sizeof(aviso) - o);
    return aviso;
}

int fs_copiar_a_clip(const char *nombre) {
    SECCION_CRITICA;
    int i = buscar(nombre, dir_actual);
    if (i == -1 || nodos[i].tipo != NODO_ARCH) {
        kprint("Error: archivo '"); kprint(nombre); kprint("' no encontrado.\n");
        return -1;
    }
    if (!(nodos[i].permisos & PERM_R)) {
        kprint("Permiso denegado: archivo sin permiso de lectura (r).\n");
        return -1;
    }
    int n = (int)nodos[i].tam;
    if (n == 0) {
        clip_limpiar();
        kprint("El archivo está vacío (portapapeles vaciado).\n");
        return 0;
    }
    if (n > MAX_ARCHIVO - 1) n = MAX_ARCHIVO - 1;
    n = leer_contenido(i, 0, edit_buf, n);
    clip_copiar(edit_buf, n);
    kprint("Copiados "); kprint_dec((uint32_t)n);
    kprint(" bytes de '"); kprint(nombre); kprint("' al portapapeles (usa Ctrl+V).\n");
    return 0;
}

int fs_edit(const char *nombre) {
    SECCION_CRITICA;
    if (!puede_escribir_rol()) return -1;
    int recien_creado = 0;
    int i = buscar(nombre, dir_actual);
    if (i == -1) {
        i = fs_touch(nombre);
        if (i == -1) return -1;
        recien_creado = 1;
    }
    if (nodos[i].tipo != NODO_ARCH) {
        kprint("Error: no se puede editar un directorio.\n");
        return -1;
    }
    if (!(nodos[i].permisos & PERM_R)) {
        kprint("Permiso denegado: archivo sin permiso de lectura (r).\n");
        return -1;
    }
    if (!(nodos[i].permisos & PERM_W)) {
        kprint("Permiso denegado: archivo sin permiso de escritura (w).\n");
        return -1;
    }

    editor_t e = { nombre, 0, 0, -1, 0 };
    e.len = leer_todo(i, edit_buf, MAX_ARCHIVO);   /* Mejora 6: hasta 32 KB */
    e.cur = e.len;
    des_iniciar();                                 /* Mejora 15: historial vacío */
    int mod = recien_creado;
    const char *aviso = "";

    int guardar = 0;
    int sin_cambios = 0;
    while (1) {
        int sa = 0, sb = 0;
        edit_sel_rango(e.cur, e.sel_ini, &sa, &sb);
        mod = recien_creado || !contenido_igual(i, edit_buf, e.len);
        krender_editor_doc(nombre, edit_buf, e.len, e.cur, sa, sb, MAX_ARCHIVO - 1, mod, &e.scroll_row, aviso);
        aviso = "";

        int k = teclado_getkey();
        int con_shift = (k >= KEY_S_UP && k <= KEY_S_END);
        if (con_shift && e.sel_ini < 0) e.sel_ini = e.cur;     /* Shift+flecha: empieza a seleccionar */
        if (k == KEY_ESC) {
            if (!mod) {
                sin_cambios = 1;
                break;
            }
            int decision = kconfirmar_guardar(nombre);
            if (decision == -1) continue;
            guardar = decision;
            break;
        } else if (k == KEY_LEFT) {
            if (sb > sa) e.cur = sa;
            else if (e.cur > 0) e.cur--;
            e.sel_ini = -1;
        } else if (k == KEY_RIGHT) {
            if (sb > sa) e.cur = sb;
            else if (e.cur < e.len) e.cur++;
            e.sel_ini = -1;
        } else if (k == KEY_UP) {
            e.sel_ini = -1;
            e.cur = edit_subir(edit_buf, e.cur);
        } else if (k == KEY_DOWN) {
            e.sel_ini = -1;
            e.cur = edit_bajar(edit_buf, e.len, e.cur);
        } else if (k == KEY_HOME) {
            e.sel_ini = -1;
            e.cur = edit_inicio_linea(edit_buf, e.cur);
        } else if (k == KEY_END) {
            e.sel_ini = -1;
            e.cur = edit_fin_linea(edit_buf, e.len, e.cur);
        } else if (k == KEY_PGUP) {
            e.sel_ini = -1;
            for (int r = 0; r < 10; r++) e.cur = edit_subir(edit_buf, e.cur);
        } else if (k == KEY_PGDN) {
            e.sel_ini = -1;
            for (int r = 0; r < 10; r++) e.cur = edit_bajar(edit_buf, e.len, e.cur);
        } else if (k == KEY_S_LEFT) {
            if (e.cur > 0) e.cur--;
        } else if (k == KEY_S_RIGHT) {
            if (e.cur < e.len) e.cur++;
        } else if (k == KEY_S_UP) {
            e.cur = edit_subir(edit_buf, e.cur);
        } else if (k == KEY_S_DOWN) {
            e.cur = edit_bajar(edit_buf, e.len, e.cur);
        } else if (k == KEY_S_HOME) {
            e.cur = edit_inicio_linea(edit_buf, e.cur);
        } else if (k == KEY_S_END) {
            e.cur = edit_fin_linea(edit_buf, e.len, e.cur);
        } else if (k == KEY_CTRL_Z) {                          /* Mejora 15 */
            e.sel_ini = -1;
            aviso = des_deshacer(edit_buf, &e.len, &e.cur)
                    ? (des_pasos() ? "Deshecho. Ctrl+Z: seguir | Ctrl+Y: rehacer"
                                   : "Deshecho todo. Ctrl+Y: rehacer")
                    : "No hay nada más que deshacer";
        } else if (k == KEY_CTRL_Y) {
            e.sel_ini = -1;
            aviso = des_rehacer(edit_buf, &e.len, &e.cur) ? "Rehecho" : "No hay nada que rehacer";
        } else if (k == KEY_CTRL_F) {
            edit_patron_de_seleccion(&e);
            if (edit_pedir("Buscar: ", "Enter: buscar | ESC: cancelar", edit_patron, sizeof(edit_patron)) && edit_patron[0]) {
                if (sb > sa) e.cur = sa;                       /* que no salte la palabra seleccionada */
                aviso = edit_ir_a_siguiente(&e);
            }
        } else if (k == KEY_F3) {
            aviso = edit_ir_a_siguiente(&e);
        } else if (k == KEY_CTRL_R) {
            aviso = edit_reemplazar(&e);
        } else if (k == KEY_CTRL_A) {
            if (e.len > 0) { e.sel_ini = 0; e.cur = e.len; aviso = "Todo seleccionado"; }
        } else if (k == KEY_CTRL_C) {
            if (sb > sa) {
                clip_copiar(edit_buf + sa, sb - sa);
                aviso = "Selección copiada al portapapeles";
            } else {
                int li = edit_inicio_linea(edit_buf, e.cur);
                int lf = edit_fin_linea(edit_buf, e.len, e.cur);
                if (lf > li) {
                    clip_copiar(edit_buf + li, lf - li);
                    aviso = "Línea actual copiada al portapapeles";
                }
            }
        } else if (k == KEY_CTRL_X) {
            if (sb > sa) {
                clip_copiar(edit_buf + sa, sb - sa);
                edit_poner(&e, "", 0, DES_OTRO);
                aviso = "Selección cortada al portapapeles";
            } else {
                int li = edit_inicio_linea(edit_buf, e.cur);
                int lf = edit_fin_linea(edit_buf, e.len, e.cur);
                if (lf > li) {
                    clip_copiar(edit_buf + li, lf - li);
                    int fin_del = (lf < e.len && edit_buf[lf] == '\n') ? lf + 1 : lf;
                    des_cambiar(edit_buf, &e.len, MAX_ARCHIVO - 1, li, fin_del - li, "", 0, DES_OTRO);
                    e.cur = li;
                    e.sel_ini = -1;
                    aviso = "Línea cortada al portapapeles";
                }
            }
        } else if (k == KEY_CTRL_V) {
            const char *cl = clip_obtener();
            int clen = clip_largo();
            int cabe = MAX_ARCHIVO - 1 - (e.len - (sb - sa));
            int n = 0;
            for (int m = 0; m < clen && n < cabe; m++) {
                uint8_t ch = (uint8_t)cl[m];
                if (ch < 32 && ch != '\n') continue;
                edit_trabajo[n++] = (char)ch;
            }
            if (n > 0) edit_poner(&e, edit_trabajo, n, DES_OTRO);
            aviso = n > 0 ? "Texto pegado desde el portapapeles" : "Portapapeles vacío";
        } else if (k == KEY_BS) {
            if (sb > sa) edit_poner(&e, "", 0, DES_OTRO);
            else if (e.cur > 0) {
                e.cur--;
                des_cambiar(edit_buf, &e.len, MAX_ARCHIVO - 1, e.cur, 1, "", 0, DES_BORRAR);
            }
        } else if (k == KEY_DEL) {
            if (sb > sa) edit_poner(&e, "", 0, DES_OTRO);
            else if (e.cur < e.len) des_cambiar(edit_buf, &e.len, MAX_ARCHIVO - 1, e.cur, 1, "", 0, DES_BORRAR);
        } else if (k == KEY_TAB) {
            if (edit_poner(&e, "  ", 2, DES_OTRO) != 0) aviso = "Límite máximo alcanzado (32 KB por archivo)";
        } else if (k == KEY_ENTER || (k >= 32 && k < 0x100)) {
            char ch = (char)k;
            if (edit_poner(&e, &ch, 1, DES_ESCRIBIR) != 0) aviso = "Límite máximo alcanzado (32 KB por archivo)";
        }
        if (con_shift && e.sel_ini == e.cur) e.sel_ini = -1;
    }

    kclear();
    if (sin_cambios) {
        kprint("Sin cambios en '");
        kprint(nombre);
        kprint("'.\n");
    } else if (guardar) {
        const char *err = 0;
        if (escribir_contenido(i, edit_buf, (uint32_t)e.len, &err) != 0) {
            /* Sin bloques libres: se avisa y el archivo queda como estaba */
            if (recien_creado) liberar_nodo(i);
            kprint("Error: "); kprint(err); kprint(". No se guardó '"); kprint(nombre); kprint("'.\n");
            return -1;
        }
        audit_registrar(LOG_INFO, kernel_usuario_corto(), "EDITAR", nombre);
        kprint("Archivo '");
        kprint(nombre);
        kprint("' guardado en RAM (");
        kprint_dec(nodos[i].tam);
        kprint(" bytes). Se guardará solo en disco (autoguardado).\n");
    } else {
        if (recien_creado) {
            /* Corrección (depuración): el nodo se marca como sucio.
             * Antes se restauraba fs_dirty sin marcar el nodo. Si mientras
             * se editaba había saltado el autoguardado, el disco ya tenía
             * este archivo y nunca se borraba de allí: la suma de control
             * del superbloque dejaba de coincidir y en el siguiente
             * arranque se perdían TODOS los archivos. */
            liberar_nodo(i);
        }
        kprint("Cambios descartados en '");
        kprint(nombre);
        kprint("'. No se guardó la edición.\n");
    }
    return 0;
}

int fs_chmod(const char *modo_str, const char *nombre) {
    SECCION_CRITICA;
    if (rol_actual != ROL_ADMIN) {
        audit_registrar(LOG_ALERT, kernel_usuario_corto(), "DENEGADO", "chmod no autorizado");
        kprint("Permiso denegado: solo el Administrador puede cambiar permisos.\n");
        return -1;
    }
    if (slen(modo_str) != 3 ||
        modo_str[0] < '0' || modo_str[0] > '7' ||
        modo_str[1] < '0' || modo_str[1] > '7' ||
        modo_str[2] < '0' || modo_str[2] > '7') {
        kprint("Uso: chmod <modo> <archivo/dir> (ej: chmod 644 nota.txt)\n");
        return -1;
    }
    int i = buscar(nombre, dir_actual);
    if (i == -1) {
        kprint("Error: archivo o directorio no encontrado.\n");
        return -1;
    }
    uint16_t u = (uint16_t)(modo_str[0] - '0');
    uint16_t g = (uint16_t)(modo_str[1] - '0');
    uint16_t o = (uint16_t)(modo_str[2] - '0');
    nodos[i].permisos = (uint16_t)((u << 6) | (g << 3) | o);
    marcar_sucio(i);
    {
        char det[40]; int p = 0;
        for (int k = 0; k < 3 && p < 38; k++) det[p++] = modo_str[k];
        det[p++] = ' ';
        for (int k = 0; nodos[i].nombre[k] && p < 39; k++) det[p++] = nodos[i].nombre[k];
        det[p] = '\0';
        audit_registrar(LOG_WARN, kernel_usuario_corto(), "CHMOD", det);
    }

    kprint("Permisos actualizados: ");
    imprimir_permisos(nodos[i].tipo, nodos[i].permisos);
    kprint("  ");
    kprint(nodos[i].nombre);
    kprint("\n");
    return 0;
}

/* Copiar archivo: cp <origen> <destino | directorio> */
int fs_cp(const char *origen, const char *destino) {
    SECCION_CRITICA;
    if (!puede_escribir_rol()) return -1;

    int src = buscar(origen, dir_actual);
    if (src == -1) {
        kprint("Error: archivo origen '"); kprint(origen); kprint("' no encontrado.\n");
        return -1;
    }
    if (nodos[src].tipo != NODO_ARCH) {
        kprint("Error: '"); kprint(origen); kprint("' es un directorio. 'cp' solo copia archivos.\n");
        return -1;
    }
    if (!(nodos[src].permisos & PERM_R)) {
        kprint("Permiso denegado: archivo origen sin permiso de lectura (r).\n");
        return -1;
    }

    /* Comprobar si destino es un directorio destino (/, .. o carpeta existente) */
    int es_dir_dest = 0;
    int16_t dir_dest = dir_actual;
    const char *nombre_final = destino;

    if (scmp(destino, "/") == 0) {
        es_dir_dest = 1;
        dir_dest = -1;
        nombre_final = nodos[src].nombre;
    } else if (scmp(destino, "..") == 0) {
        es_dir_dest = 1;
        dir_dest = (dir_actual == -1) ? -1 : nodos[dir_actual].padre;
        nombre_final = nodos[src].nombre;
    } else {
        int ex = buscar(destino, dir_actual);
        if (ex != -1 && nodos[ex].tipo == NODO_DIR) {
            es_dir_dest = 1;
            dir_dest = (int16_t)ex;
            nombre_final = nodos[src].nombre;
        }
    }

    if (es_dir_dest) {
        if (dir_dest != -1) {
            if (!(nodos[dir_dest].permisos & PERM_X) || !(nodos[dir_dest].permisos & PERM_W)) {
                kprint("Permiso denegado: directorio destino sin permiso de acceso/escritura (wx).\n");
                return -1;
            }
        }
        if (dir_dest == dir_actual) {
            kprint("Error: origen y destino son el mismo archivo.\n");
            return -1;
        }
    } else {
        if (!dir_permiso(PERM_W)) {
            kprint("Permiso denegado: el directorio actual no permite escritura (w).\n");
            return -1;
        }
        if (!nombre_valido(destino)) return -1;
    }

    int dst = buscar(nombre_final, dir_dest);
    if (dst == src) {
        kprint("Error: origen y destino son el mismo archivo.\n");
        return -1;
    }
    if (dst != -1) {
        if (nodos[dst].tipo != NODO_ARCH) {
            kprint("Error: ya existe un directorio con ese nombre en el destino.\n");
            return -1;
        }
        if (!(nodos[dst].permisos & PERM_W)) {
            kprint("Permiso denegado: el archivo destino no permite escritura (w).\n");
            return -1;
        }
    } else {
        if (bloques_para(nodos[src].tam) > fs_bloques_libres()) {
            kprint("Error: disco lleno, no quedan bloques libres para la copia.\n");
            return -1;
        }
        dst = nodo_libre();
        if (dst == -1) {
            kprint("Error: no quedan nodos libres (máximo " MAX_NODOS_TXT ").\n");
            return -1;
        }
        nodos[dst].tipo = NODO_ARCH;
        nodos[dst].padre = dir_dest;
        nodos[dst].permisos = nodos[src].permisos;
        scpy(nodos[dst].nombre, nombre_final, MAX_NOMBRE);
        nodos[dst].tam = 0;
        nodos[dst].datos[0] = '\0';
        primer_bloque[dst] = SIN_BLOQUE;
    }

    /* Mejora 6: se copia todo el contenido (nodo + bloques) */
    int largo = leer_contenido(src, 0, edit_buf, MAX_ARCHIVO - 1);
    const char *err = 0;
    if (escribir_contenido(dst, edit_buf, (uint32_t)largo, &err) != 0) {
        kprint("Error: "); kprint(err); kprint(".\n");
        return -1;
    }

    kprint("Copiado: ");
    imprimir_ruta_nodo((int16_t)src);
    kprint(" -> ");
    imprimir_ruta_nodo((int16_t)dst);
    kprint("\n");
    return 0;
}

/* Mover o renombrar archivo/directorio: mv <origen> <nuevo_nombre | directorio> */
int fs_mv(const char *origen, const char *destino) {
    SECCION_CRITICA;
    if (!puede_escribir_rol()) return -1;
    if (!dir_permiso(PERM_W)) {
        kprint("Permiso denegado: el directorio actual no permite escritura (w).\n");
        return -1;
    }

    int src = buscar(origen, dir_actual);
    if (src == -1) {
        kprint("Error: '"); kprint(origen); kprint("' no encontrado.\n");
        return -1;
    }
    if (!(nodos[src].permisos & PERM_W)) {
        kprint("Permiso denegado: '"); kprint(origen); kprint("' no tiene permiso de escritura (w).\n");
        return -1;
    }

    /* Comprobar si destino es una carpeta destino (/, .. o subdirectorio) */
    int es_mover = 0;
    int16_t dir_dest = dir_actual;

    if (scmp(destino, "/") == 0) {
        es_mover = 1;
        dir_dest = -1;
    } else if (scmp(destino, "..") == 0) {
        es_mover = 1;
        dir_dest = (dir_actual == -1) ? -1 : nodos[dir_actual].padre;
    } else {
        int ex = buscar(destino, dir_actual);
        if (ex != -1) {
            if (nodos[ex].tipo == NODO_DIR) {
                es_mover = 1;
                dir_dest = (int16_t)ex;
            } else {
                kprint("Error: ya existe un archivo llamado '");
                kprint(destino);
                kprint("'. Usa otro nombre.\n");
                return -1;
            }
        }
    }

    if (es_mover) {
        if (dir_dest == dir_actual) {
            kprint("Aviso: el elemento ya se encuentra en ese directorio.\n");
            return 0;
        }
        if (nodos[src].tipo == NODO_DIR && es_descendiente(dir_dest, (int16_t)src)) {
            kprint("Error: no se puede mover un directorio dentro de sí mismo.\n");
            return -1;
        }
        if (dir_dest != -1) {
            if (!(nodos[dir_dest].permisos & PERM_X) || !(nodos[dir_dest].permisos & PERM_W)) {
                kprint("Permiso denegado: directorio destino sin permiso de acceso/escritura (wx).\n");
                return -1;
            }
        }
        if (buscar(nodos[src].nombre, dir_dest) != -1) {
            kprint("Error: ya existe un elemento con ese nombre en el directorio destino.\n");
            return -1;
        }
        nodos[src].padre = dir_dest;
        marcar_sucio(src);
        kprint("Movido a: ");
        imprimir_ruta_nodo((int16_t)src);
        kprint("\n");
        return 0;
    }

    if (!nombre_valido(destino)) return -1;
    scpy(nodos[src].nombre, destino, MAX_NOMBRE);
    marcar_sucio(src);
    kprint("Renombrado: '"); kprint(origen); kprint("' -> '"); kprint(destino); kprint("'\n");
    return 0;
}

static void find_rec(int16_t padre, const char *patron, int *total) {
    for (int i = 0; i < MAX_NODOS; i++) {
        if (nodos[i].tipo == NODO_LIBRE || nodos[i].padre != padre) continue;

        if (contiene_ci(nodos[i].nombre, patron)) {
            (*total)++;
            kset_color(0x0B);
            kprint("  [NOMBRE]    ");
            kset_color(0x0F);
            imprimir_ruta_nodo((int16_t)i);
            if (nodos[i].tipo == NODO_DIR) kputc('/');
            kset_color(0x07);
            kprint("\n");
        }

        if (nodos[i].tipo == NODO_ARCH && (nodos[i].permisos & PERM_R)) {
            if (archivo_contiene(i, patron)) {
                (*total)++;
                kset_color(0x0E);
                kprint("  [CONTENIDO] ");
                kset_color(0x07);
                imprimir_ruta_nodo((int16_t)i);
                kprint("\n");
            }
        }

        if (nodos[i].tipo == NODO_DIR &&
            (nodos[i].permisos & PERM_R) && (nodos[i].permisos & PERM_X)) {
            find_rec((int16_t)i, patron, total);
        }
    }
}

void fs_find(const char *patron) {
    SECCION_CRITICA;
    if (!patron || !patron[0]) {
        kprint("Uso: find <texto>   (busca en nombres y contenido de archivos)\n");
        return;
    }
    kset_color(0x0D);
    kprint("=== Búsqueda en TIC340FS: \""); kprint(patron); kprint("\" ===\n");
    kset_color(0x07);
    int total = 0;
    find_rec(-1, patron, &total);
    if (total == 0) {
        kprint("  No se encontraron coincidencias.\n");
    } else {
        kset_color(0x0A);
        kprint("Total: "); kprint_dec((uint32_t)total);
        kprint(total == 1 ? " coincidencia.\n" : " coincidencias.\n");
        kset_color(0x07);
    }
}

int fs_stat(const char *nombre) {
    SECCION_CRITICA;
    if (scmp(nombre, "/") == 0 || (scmp(nombre, ".") == 0 && dir_actual == -1)) {
        int hijos = 0;
        for (int i = 0; i < MAX_NODOS; i++)
            if (nodos[i].tipo != NODO_LIBRE && nodos[i].padre == -1) hijos++;
        kset_color(0x0D); kprint("=== Información del nodo (stat) ===\n");
        kset_color(0x0B); kprint("  Inodo    : "); kset_color(0x0F); kprint("raíz (-1)  |  Tipo: Directorio raíz\n");
        kset_color(0x0B); kprint("  Ruta     : "); kset_color(0x0F); kprint("/\n");
        kset_color(0x0B); kprint("  Permisos : "); kset_color(0x07); kprint("drwxr-xr-x (0755)\n");
        kset_color(0x0B); kprint("  Hijos    : "); kset_color(0x07); kprint_dec((uint32_t)hijos); kprint(" elemento(s)\n");
        return 0;
    }

    int idx = (scmp(nombre, ".") == 0) ? (int)dir_actual : buscar(nombre, dir_actual);
    if (idx == -1) {
        kprint("Error: '"); kprint(nombre); kprint("' no encontrado.\n");
        return -1;
    }

    nodo_t *nd = &nodos[idx];
    kset_color(0x0D); kprint("=== Información del nodo (stat) ===\n");
    kset_color(0x0B); kprint("  Inodo    : ");
    kset_color(0x0F); kputc('#'); kprint_dec((uint32_t)idx);
    kset_color(0x0B); kprint("    Tipo: ");
    kset_color(0x0F); kprint(nd->tipo == NODO_DIR ? "Directorio\n" : "Archivo regular\n");

    kset_color(0x0B); kprint("  Nombre   : ");
    kset_color(0x0F); kprint(nd->nombre);
    kset_color(0x0B); kprint("    Ruta: ");
    kset_color(0x07); imprimir_ruta_nodo((int16_t)idx);
    if (nd->tipo == NODO_DIR) kputc('/');
    kprint("\n");

    kset_color(0x0B); kprint("  Permisos : ");
    kset_color(0x0A); imprimir_permisos(nd->tipo, nd->permisos);
    kset_color(0x07); kprint("  (octal "); imprimir_octal(nd->permisos); kprint(")  [");
    kprint((nd->permisos & PERM_R) ? "R:Sí " : "R:No ");
    kprint((nd->permisos & PERM_W) ? "W:Sí " : "W:No ");
    kprint((nd->permisos & PERM_X) ? "X:Sí]\n" : "X:No]\n");

    if (nd->tipo == NODO_ARCH) {
        kset_color(0x0B); kprint("  Tamaño   : ");
        kset_color(0x0F); kprint_dec(nd->tam);
        kset_color(0x07); kprint(" / "); kprint_dec(MAX_ARCHIVO - 1); kprint(" bytes\n");
        /* Mejora 6: dónde están sus datos */
        int nb = bloques_de(idx);
        kset_color(0x0B); kprint("  Bloques  : ");
        kset_color(0x07);
        if (nb == 0) kprint("ninguno (cabe dentro del nodo)\n");
        else {
            kprint_dec((uint32_t)nb); kprint(" de 512 B encadenados con la FAT (usa 'bloques ");
            kprint(nd->nombre); kprint("')\n");
        }
    } else {
        int hijos = 0;
        for (int j = 0; j < MAX_NODOS; j++)
            if (nodos[j].tipo != NODO_LIBRE && nodos[j].padre == idx) hijos++;
        kset_color(0x0B); kprint("  Contenido: ");
        kset_color(0x0F); kprint_dec((uint32_t)hijos);
        kset_color(0x07); kprint(" elemento(s) directo(s)\n");
    }

    kset_color(0x0B); kprint("  Padre    : ");
    kset_color(0x07);
    if (nd->padre == -1) kprint("/ (raíz)\n");
    else {
        kputc('#'); kprint_dec((uint32_t)nd->padre);
        kprint(" ("); imprimir_ruta_nodo(nd->padre); kprint(")\n");
    }
    return 0;
}

void fs_df(void) {
    SECCION_CRITICA;
    int usados = 0, archs = 0, dirs = 0;
    uint32_t bytes_usados = 0;
    fs_contar_nodos(&usados, &archs, &dirs, &bytes_usados);
    int libres = MAX_NODOS - usados;
    int pct_nodos = (usados * 100) / MAX_NODOS;
    /* Mejora 6: capacidad = lo que cabe en los nodos + los bloques */
    uint32_t cap_datos = MAX_NODOS * FS_EN_NODO + FS_NUM_BLOQUES * FS_BLOQUE;
    uint32_t pct_datos = (bytes_usados * 100) / cap_datos;
    int bl_libres = fs_bloques_libres();
    int bl_usados = FS_NUM_BLOQUES - bl_libres;
    uint32_t sectores_tabla = SECTORES_NODOS;

    kset_color(0x0D);
    kprint("=== Espacio del Sistema de Archivos (TIC340FS) ===\n");

    kset_color(0x0B); kprint("  Nodos    : ");
    kset_color(0x0F); kprint_dec((uint32_t)usados);
    kset_color(0x07); kprint(" / "); kprint_dec(MAX_NODOS);
    kprint(" usados ("); kprint_dec((uint32_t)pct_nodos); kprint("%)  [");
    int llenos = (usados * 20) / MAX_NODOS;
    kset_color(pct_nodos >= 80 ? 0x0C : 0x0A);
    for (int i = 0; i < 20; i++) kputc(i < llenos ? '#' : '.');
    kset_color(0x07); kprint("]\n");

    kset_color(0x0B); kprint("  Desglose : ");
    kset_color(0x07); kprint("Archivos="); kprint_dec((uint32_t)archs);
    kprint("  |  Directorios="); kprint_dec((uint32_t)dirs);
    kprint("  |  Libres="); kset_color(0x0A); kprint_dec((uint32_t)libres);
    kset_color(0x07); kprint("\n");

    kset_color(0x0B); kprint("  Datos    : ");
    kset_color(0x0F); kprint_dec(bytes_usados);
    kset_color(0x07); kprint(" / "); kprint_dec(cap_datos);
    kprint(" bytes ("); kprint_dec(pct_datos); kprint("%)\n");

    kset_color(0x0B); kprint("  Bloques  : ");
    kset_color(0x0F); kprint_dec((uint32_t)bl_usados);
    kset_color(0x07); kprint(" / "); kprint_dec(FS_NUM_BLOQUES);
    kprint(" usados de 512 B  |  libres: "); kset_color(0x0A); kprint_dec((uint32_t)bl_libres);
    kset_color(0x07); kprint("\n");

    kset_color(0x0B); kprint("  Disco ATA: ");
    kset_color(0x07); kprint("Superbloque LBA 1 + ");
    kprint_dec(sectores_tabla); kprint(" sectores de nodos (LBA 2..");
    kprint_dec(1 + sectores_tabla); kprint(")\n");
    kprint("             FAT en LBA "); kprint_dec(LBA_FAT); kprint("..");
    kprint_dec(LBA_FAT + SECTORES_FAT - 1u); kprint("  |  bloques en LBA ");
    kprint_dec(LBA_BLOQUES); kprint(".."); kprint_dec(LBA_BLOQUES + FS_NUM_BLOQUES - 1u); kprint("\n");
    kprint("             Segunda tabla: nodos "); kprint_dec(NODOS_BASE); kprint(".."); kprint_dec(MAX_NODOS - 1);
    kprint(" en LBA "); kprint_dec(LBA_EXTRA); kprint("..");
    kprint_dec(LBA_NODOS_EXTRA + NODOS_EXTRA * SECT_POR_NODO - 1u); kprint("\n");

    kset_color(0x0B); kprint("  Estado   : ");
    if (fs_disco_st == -2) {
        kset_color(0x0C); kprint("Sin disco ATA (solo RAM)");
    } else if (fs_dirty) {
        kset_color(0x0E); kprint("Hay cambios sin guardar en disco (usa 'save')");
    } else {
        kset_color(0x0A); kprint("Sincronizado con disco ATA");
    }
    kset_color(0x07); kprint("\n");
}

void fs_ls(const char *ruta) {
    SECCION_CRITICA;
    int16_t d = dir_actual;
    if (ruta && ruta[0] && resolver_dir(ruta, &d) != 0) return;
    if (d != -1 && !(nodos[d].permisos & PERM_R)) {
        kprint("Permiso denegado: directorio sin permiso de lectura (r).\n");
        return;
    }
    int hay = 0;
    for (int i = 0; i < MAX_NODOS; i++) {
        if (nodos[i].tipo != NODO_LIBRE && nodos[i].padre == d) {
            hay = 1;
            imprimir_permisos(nodos[i].tipo, nodos[i].permisos);
            kprint("  ");
            kprint(nodos[i].nombre);
            if (nodos[i].tipo == NODO_DIR) kprint("/\n");
            else kprint("\n");
        }
    }
    if (!hay) kprint("(directorio vacío)\n");
}

void fs_tree(int16_t padre, int nivel) {
    SECCION_CRITICA;
    if (padre == -1 && nivel == 0) kprint("/\n");
    for (int i = 0; i < MAX_NODOS; i++) {
        if (nodos[i].tipo != NODO_LIBRE && nodos[i].padre == padre) {
            for (int j = 0; j < nivel; j++) kprint("  ");
            kprint("|- ");
            imprimir_permisos(nodos[i].tipo, nodos[i].permisos);
            kprint(" ");
            kprint(nodos[i].nombre);
            if (nodos[i].tipo == NODO_DIR) {
                kprint("/\n");
                fs_tree((int16_t)i, nivel + 1);
            } else {
                kprint("\n");
            }
        }
    }
}

static int resolver_dir(const char *ruta, int16_t *salida) {
    int16_t d = (ruta[0] == '/') ? -1 : dir_actual;
    const char *p = ruta;
    char comp[MAX_NOMBRE];
    while (*p) {
        while (*p == '/') p++;
        if (!*p) break;
        int n = 0, largo = 0;
        while (*p && *p != '/') {
            if (n < MAX_NOMBRE - 1) comp[n++] = *p;
            largo++;
            p++;
        }
        comp[n] = '\0';
        if (largo > MAX_NOMBRE - 1) { kprint("Error: nombre demasiado largo en la ruta.\n"); return -1; }
        if (scmp(comp, ".") == 0) continue;
        if (scmp(comp, "..") == 0) {
            if (d != -1) d = nodos[d].padre;
            continue;
        }
        int i = buscar(comp, d);
        if (i == -1 || nodos[i].tipo != NODO_DIR) {
            kprint("Directorio no encontrado: ");
            kprint(comp);
            kprint("\n");
            return -1;
        }
        if (!(nodos[i].permisos & PERM_X)) {
            kprint("Permiso denegado: '");
            kprint(comp);
            kprint("' no tiene permiso de acceso (x).\n");
            return -1;
        }
        d = (int16_t)i;
    }
    *salida = d;
    return 0;
}

int fs_cd(const char *ruta) {
    SECCION_CRITICA;
    int16_t d;
    if (resolver_dir(ruta, &d) != 0) return -1;
    dir_actual = d;
    return 0;
}

int fs_rma(const char *nombre) {
    SECCION_CRITICA;
    if (!puede_eliminar_rol("archivos")) return -1;
    if (!dir_permiso(PERM_W)) {
        kprint("Permiso denegado: el directorio actual no permite escritura (w).\n");
        return -1;
    }
    int i = buscar(nombre, dir_actual);
    if (i == -1) { kprint("Error: archivo no encontrado.\n"); return -1; }
    if (nodos[i].tipo != NODO_ARCH) {
        kprint("Error: '");
        kprint(nombre);
        kprint("' es un directorio. Usa 'rme' para eliminar directorios.\n");
        return -1;
    }
    if (!(nodos[i].permisos & PERM_W)) {
        kprint("Permiso denegado: archivo protegido sin permiso de escritura (w).\n");
        return -1;
    }
    /* Mejora 10: el archivo va a la Papelera (se puede recuperar) */
    const char *err = 0;
    int r = eliminar_o_papelera(i, &err);
    if (r < 0) { kprint("Error: "); kprint(err ? err : "no se pudo eliminar"); kprint(".\n"); return -1; }
    audit_registrar(LOG_WARN, kernel_usuario_corto(), "ELIM_ARCH", nombre);
    kprint("Archivo '");
    kprint(nombre);
    if (r == 2) kprint("' borrado para siempre (estaba en la Papelera).\n");
    else kprint("' enviado a la Papelera. Recupéralo con: papelera restaurar <nombre>\n");
    return 0;
}

int fs_rme(const char *nombre) {
    SECCION_CRITICA;
    if (!puede_eliminar_rol("directorios")) return -1;
    if (!dir_permiso(PERM_W)) {
        kprint("Permiso denegado: el directorio actual no permite escritura (w).\n");
        return -1;
    }
    int i = buscar(nombre, dir_actual);
    if (i == -1) { kprint("Error: directorio no encontrado.\n"); return -1; }
    if (nodos[i].tipo != NODO_DIR) {
        kprint("Error: '");
        kprint(nombre);
        kprint("' es un archivo. Usa 'rma' para eliminar archivos.\n");
        return -1;
    }
    if (!(nodos[i].permisos & PERM_W)) {
        kprint("Permiso denegado: directorio protegido sin permiso de escritura (w).\n");
        return -1;
    }
    /* Mejora 10: la carpeta va entera a la Papelera, con todo lo que tiene
     * dentro (antes había que vaciarla a mano). Se puede recuperar. */
    const char *err = 0;
    int r = eliminar_o_papelera(i, &err);
    if (r < 0) { kprint("Error: "); kprint(err ? err : "no se pudo eliminar"); kprint(".\n"); return -1; }
    audit_registrar(LOG_WARN, kernel_usuario_corto(), "ELIM_DIR", nombre);
    kprint("Directorio '");
    kprint(nombre);
    if (r == 2) kprint("' borrado para siempre (estaba en la Papelera).\n");
    else kprint("' enviado a la Papelera con su contenido. Recupéralo con: papelera restaurar <nombre>\n");
    return 0;
}

static void llenar_superbloque_v3(uint32_t cksum, uint32_t cksum_bloques) {
    for (int i = 0; i < 512; i++) sec_buf[i] = 0;
    superbloque_t *sb = (superbloque_t *)sec_buf;
    const char *magic = "TIC340FS";
    for (int i = 0; i < 8; i++) sb->firma[i] = magic[i];
    sb->version      = FS_VERSION_V3;
    sb->total_nodos  = NODOS_BASE;   /* los demás van en la segunda tabla (Mejora 14) */
    sb->checksum     = cksum;
    sb->max_datos    = MAX_DATOS;
    sb->pref_kbd     = pref_kbd_mem;
    sb->pref_tz      = pref_tz_mem;
    sb->pref_tema    = pref_tema_mem;
    sb->pref_validas = PREFS_MAGIC;
    sb->num_bloques  = FS_NUM_BLOQUES;
    sb->tam_bloque   = FS_BLOQUE;
    sb->lba_fat      = LBA_FAT;
    sb->lba_bloques  = LBA_BLOQUES;
    sb->checksum_bloques = cksum_bloques;
    sb->tutorial_visto = tutorial_mask_mem;   /* Mejora 13 */
}

/* Mejora 6: escribe los sectores de la FAT (primer_bloque + fat) */
static int escribir_fat(void) {
    uint32_t total = TAM_PRIMER_BASE + sizeof(fat);
    for (uint32_t s = 0; s < SECTORES_FAT; s++) {
        for (uint32_t b = 0; b < 512u; b++) {
            uint32_t pos = s * 512u + b;
            if (pos < TAM_PRIMER_BASE) sec_buf[b] = ((const uint8_t *)primer_bloque)[pos];
            else if (pos < total) sec_buf[b] = ((const uint8_t *)fat)[pos - TAM_PRIMER_BASE];
            else sec_buf[b] = 0;
        }
        if (ata_write_sector_raw(LBA_FAT + s, sec_buf) != 0) return -1;
    }
    return 0;
}

/* Escribe en disco un sector de la tabla de nodos (sector s, LBA 2 + s). */
static int escribir_sector_nodos(uint32_t s) {
    const uint8_t *src = (const uint8_t *)nodos;
    uint32_t total = TAM_NODOS_BASE;
    for (int b = 0; b < 512; b++) sec_buf[b] = 0;
    uint32_t offset = s * 512u;
    uint32_t copiar = (total - offset < 512u) ? (total - offset) : 512u;
    for (uint32_t b = 0; b < copiar; b++) sec_buf[b] = src[offset + b];
    return ata_write_sector_raw(2u + s, sec_buf);
}

/* Guarda TIC340FS en el disco.
 * Si el disco ya tiene una copia válida, solo escribe los sectores de los
 * nodos sucios (Mejora 3). Si no (disco nuevo o migrado), escribe todo. */
static int escribir_fs_completo(const char **err_out) {
    uint32_t cksum = calc_checksum();
    uint32_t cksum_bloques = calc_checksum_bloques();
    uint32_t sectores = SECTORES_NODOS;
    int disco_al_dia = (fs_disco_st == 0 && !fs_migrado_v1 && !fs_es_v2);
    uint32_t escritos = 0, nodos_esc = 0;
    ult_bloques_escritos = 0;

    /* Escribir primero la tabla de nodos y por ultimo el superbloque (actualizacion mas segura) */
    if (!disco_al_dia) {
        for (uint32_t s = 0; s < sectores; s++) {
            if (escribir_sector_nodos(s) != 0) {
                if (s == 0) fs_disco_st = -2;
                if (err_out) *err_out = (s == 0) ? "No se detectó disco ATA en VirtualBox" : "Error escribiendo datos en disco ATA";
                return -1;
            }
        }
        escritos = sectores;
        for (int i = 0; i < NODOS_BASE; i++) if (nodos[i].tipo != NODO_LIBRE || nodo_sucio[i]) nodos_esc++;
    } else {
        /* Un nodo ocupa sizeof(nodo_t) bytes y puede caer en varios sectores:
         * del byte i*tam hasta (i+1)*tam - 1. Los nodos van en orden, así que
         * basta recordar el último sector escrito para no repetirlo. */
        uint32_t ultimo = 0xFFFFFFFFu;
        for (int i = 0; i < NODOS_BASE; i++) {
            if (!nodo_sucio[i]) continue;
            nodos_esc++;
            uint32_t ini = ((uint32_t)i * sizeof(nodo_t)) / 512u;
            uint32_t fin = ((uint32_t)(i + 1) * sizeof(nodo_t) - 1u) / 512u;
            for (uint32_t s = ini; s <= fin; s++) {
                if (s == ultimo) continue;
                if (escribir_sector_nodos(s) != 0) {
                    if (err_out) *err_out = "Error escribiendo datos en disco ATA";
                    return -1;
                }
                ultimo = s;
                escritos++;
            }
        }
    }

    /* Mejora 14: segunda tabla (nodos 128..511) */
    int sec_extra = escribir_nodos_extra(!disco_al_dia, &nodos_esc);
    if (sec_extra < 0) {
        if (err_out) *err_out = "Error escribiendo la segunda tabla de nodos";
        return -1;
    }
    escritos += (uint32_t)sec_extra;

    /* Mejora 6: FAT y bloques. Si el disco no estaba al día se escribe la
     * FAT entera y todos los bloques en uso; si no, solo lo que cambió. */
    if (!disco_al_dia || fat_sucia) {
        if (escribir_fat() != 0) {
            if (err_out) *err_out = "Error escribiendo la FAT en disco ATA";
            return -1;
        }
        escritos += SECTORES_FAT;
    }
    for (int b = 0; b < FS_NUM_BLOQUES; b++) {
        if (fat[b] == FAT_LIBRE) continue;                 /* bloque libre: no importa */
        if (disco_al_dia && !bloque_sucio[b]) continue;
        if (ata_write_sector_raw(LBA_BLOQUES + (uint32_t)b, bloques[b]) != 0) {
            if (err_out) *err_out = "Error escribiendo bloques en disco ATA";
            return -1;
        }
        escritos++;
        ult_bloques_escritos++;
    }

    llenar_superbloque_v3(cksum, cksum_bloques);
    if (ata_write_sector_raw(1u, sec_buf) != 0 || ata_flush() != 0) {
        if (err_out) *err_out = "Error escribiendo superbloque en disco ATA";
        return -1;
    }

    for (int i = 0; i < MAX_NODOS; i++) nodo_sucio[i] = 0;   /* todo limpio */
    for (int b = 0; b < FS_NUM_BLOQUES; b++) bloque_sucio[b] = 0;
    fat_sucia = 0;
    fs_es_v2 = 0;
    checksum_bloques_disco = cksum_bloques;
    ult_nodos_escritos = nodos_esc;
    ult_sectores_escritos = escritos + 1u;                    /* + superbloque */
    t_ultimo_guardado = reloj_uptime_seg();
    autoguardado_error = 0;

    checksum_disco = cksum;
    fs_disco_st = 0;
    fs_migrado_v1 = 0;
    fs_dirty = 0;
    prefs_cargadas = 1;
    return 0;
}

/* Sectores que escribiría un guardado completo: superbloque + nodos +
 * FAT + bloques en uso (Mejora 6) */
static uint32_t sectores_posibles(void) {
    uint32_t extra = 0;                                        /* Mejora 14 */
    for (int i = NODOS_BASE; i < MAX_NODOS; i++) if (nodos[i].tipo != NODO_LIBRE) extra += SECT_POR_NODO;
    if (extra) extra += SECTORES_CAB_EXTRA;
    return 1u + SECTORES_NODOS + SECTORES_FAT + extra + (uint32_t)(FS_NUM_BLOQUES - fs_bloques_libres());
}

/* Mejora 3: lo llama teclado_getkey() mientras espera una tecla.
 * Ese momento es seguro: ninguna operación del FS está a medias. */
void fs_autoguardado_tick(void) {
    SECCION_CRITICA;
    if (!autoguardado_on || !fs_dirty || autoguardado_error) return;
    if (rol_actual == ROL_INVITADO || fs_disco_st == -2) return;
    if (reloj_uptime_seg() - t_ultimo_guardado < autoguardado_seg) return;
    const char *err = 0;
    if (escribir_fs_completo(&err) == 0) {
        autoguardados_total++;
        audit_registrar(LOG_OK, kernel_usuario_corto(), "AUTOGUARDADO", "Cambios guardados solos");
    } else {
        autoguardado_error = 1;
    }
}

/* Comando: autoguardado [on | off | <segundos>] */
void fs_cmd_autoguardado(const char *args) {
    SECCION_CRITICA;
    while (*args == ' ') args++;
    if (scmp(args, "on") == 0) autoguardado_on = 1;
    else if (scmp(args, "off") == 0) autoguardado_on = 0;
    else if (*args >= '0' && *args <= '9') {
        uint32_t v = 0;
        while (*args >= '0' && *args <= '9') { v = v * 10u + (uint32_t)(*args - '0'); args++; }
        if (*args != '\0' || v < 10u || v > 3600u) {
            kprint("Error: el intervalo debe estar entre 10 y 3600 segundos.\n");
            return;
        }
        autoguardado_seg = v;
        autoguardado_on = 1;
    } else if (*args != '\0') {
        kprint("Uso: autoguardado [on | off | <segundos>]\n");
        return;
    }
    int sucios = 0;
    for (int i = 0; i < MAX_NODOS; i++) if (nodo_sucio[i]) sucios++;
    uint32_t total_sec = sectores_posibles();

    kset_color(0x0D); kprint("=== Guardado inteligente (bit sucio) ===\n");
    kset_color(0x0B); kprint("  Autoguardado      : ");
    kset_color(0x0F);
    if (autoguardado_on) { kprint("activado, cada "); kprint_dec(autoguardado_seg); kprint(" s\n"); }
    else kprint("desactivado\n");
    kset_color(0x0B); kprint("  Nodos sucios ahora: ");
    kset_color(0x0F); kprint_dec((uint32_t)sucios); kprint(" de "); kprint_dec(MAX_NODOS); kprint("\n");
    kset_color(0x0B); kprint("  Último guardado   : ");
    kset_color(0x0F); kprint_dec(ult_nodos_escritos); kprint(" nodo(s), ");
    kprint_dec(ult_sectores_escritos); kprint(" sector(es) de "); kprint_dec(total_sec); kprint(" posibles\n");
    kset_color(0x0B); kprint("  Autoguardados     : ");
    kset_color(0x0F); kprint_dec(autoguardados_total); kprint("\n");
    if (autoguardado_error) {
        kset_color(0x0C); kprint("  Aviso: el último autoguardado falló. Usa 'guardar' para reintentar.\n");
    }
    kset_color(0x07);
}

int fs_save(void) {
    SECCION_CRITICA;
    if (!puede_escribir_rol()) return -1;
    const char *err = 0;
    if (escribir_fs_completo(&err) != 0) {
        kprint("Error: "); kprint(err ? err : "fallo al escribir en disco ATA"); kprint(".\n");
        return -1;
    }
    audit_registrar(LOG_OK, kernel_usuario_corto(), "SAVE_ATA", "TIC340FS v3 persistido en disco");
    kprint("Guardado en disco: ");
    kprint_dec(ult_nodos_escritos); kprint(" nodo(s) y ");
    kprint_dec(ult_bloques_escritos); kprint(" bloque(s) con cambios, ");
    kprint_dec(ult_sectores_escritos); kprint(" de ");
    kprint_dec(sectores_posibles()); kprint(" sectores escritos.\n");
    return 0;
}

void fs_pwd(void) {
    SECCION_CRITICA;
    imprimir_ruta_nodo(dir_actual);
}

int fs_guardar_silencioso(const char *nombre, const char *contenido, const char **err_out) {
    SECCION_CRITICA;
    if (rol_actual == ROL_INVITADO) {
        audit_registrar(LOG_ALERT, kernel_usuario_corto(), "DENEGADO", "Invitado intento guardar cita");
        if (err_out) *err_out = "Permiso denegado: invitado es solo lectura";
        return -1;
    }
    int n = slen(nombre);
    if (n == 0 || n > MAX_NOMBRE - 1 || scmp(nombre, ".") == 0 || scmp(nombre, "..") == 0) {
        if (err_out) *err_out = "Nombre de archivo inválido";
        return -1;
    }
    for (int k = 0; k < n; k++) {
        if (nombre[k] == '/' || nombre[k] == ' ') {
            if (err_out) *err_out = "Sin '/' ni espacios en el nombre";
            return -1;
        }
    }
    if (!dir_permiso(PERM_W)) {
        if (err_out) *err_out = "Directorio actual sin permiso de escritura";
        return -1;
    }
    int idx = buscar(nombre, dir_actual);
    int nuevo = 0;
    if (idx != -1) {
        if (nodos[idx].tipo != NODO_ARCH) {
            if (err_out) *err_out = "Ya existe un directorio con ese nombre";
            return -1;
        }
        if (!(nodos[idx].permisos & PERM_W)) {
            if (err_out) *err_out = "Archivo protegido sin permiso de escritura";
            return -1;
        }
    } else {
        idx = nodo_libre();
        if (idx == -1) {
            if (err_out) *err_out = "Sin nodos libres en TIC340FS (" MAX_NODOS_TXT "/" MAX_NODOS_TXT ")";
            return -1;
        }
        nodos[idx].tipo = NODO_ARCH;
        nodos[idx].padre = dir_actual;
        nodos[idx].permisos = 0644;
        scpy(nodos[idx].nombre, nombre, MAX_NOMBRE);
        nodos[idx].tam = 0;
        nodos[idx].datos[0] = '\0';
        nuevo = 1;
    }
    if (poner_texto(idx, nuevo, contenido, err_out) != 0) return -1;
    audit_registrar(LOG_OK, kernel_usuario_corto(), "SCHOLAR_SAVE", nombre);
    return 0;
}

int fs_get_rol(void) {
    return rol_actual;
}

int fs_en_raiz(void) {
    return dir_actual == -1;
}

static void ruta_str_rec(int16_t d, char *out, int *pos, int max_len) {
    if (d == -1) return;
    ruta_str_rec(nodos[d].padre, out, pos, max_len);
    if (*pos < max_len - 1) out[(*pos)++] = '/';
    for (int i = 0; nodos[d].nombre[i] && *pos < max_len - 1; i++) {
        out[(*pos)++] = nodos[d].nombre[i];
    }
}

void fs_ruta_actual_str(char *out, int max_len) {
    SECCION_CRITICA;
    if (!out || max_len < 2) return;
    if (dir_actual == -1) {
        out[0] = '/';
        out[1] = '\0';
        return;
    }
    int pos = 0;
    ruta_str_rec(dir_actual, out, &pos, max_len);
    out[pos] = '\0';
}

/* Lista primero carpetas y luego archivos del directorio actual */
int fs_listar_dir_actual(fs_item_t *out, int max_out) {
    SECCION_CRITICA;
    if (!dir_permiso(PERM_R)) return -1;
    int n = 0;
    for (int fase = 0; fase < 2; fase++) {
        uint8_t tipo_busc = (fase == 0) ? NODO_DIR : NODO_ARCH;
        for (int i = 0; i < MAX_NODOS && n < max_out; i++) {
            if (nodos[i].tipo == tipo_busc && nodos[i].padre == dir_actual) {
                out[n].id = (int16_t)i;
                out[n].tipo = nodos[i].tipo;
                out[n].permisos = nodos[i].permisos;
                out[n].tam = nodos[i].tam;
                scpy(out[n].nombre, nodos[i].nombre, MAX_NOMBRE);
                n++;
            }
        }
    }
    return n;
}

int fs_leer_archivo_buf(const char *nombre, char *out, int max_len) {
    SECCION_CRITICA;
    int i = buscar(nombre, dir_actual);
    if (i == -1 || nodos[i].tipo != NODO_ARCH) return -1;
    if (!(nodos[i].permisos & PERM_R)) return -2;
    return leer_todo(i, out, max_len);   /* Mejora 6: nodo + bloques */
}

int fs_mkdir_silencioso(const char *nombre, const char **err_out) {
    SECCION_CRITICA;
    if (rol_actual == ROL_INVITADO) {
        audit_registrar(LOG_ALERT, kernel_usuario_corto(), "DENEGADO", "Invitado intento crear carpeta");
        if (err_out) *err_out = "Modo Invitado: solo tienes permiso de lectura";
        return -1;
    }
    int n = slen(nombre);
    if (n == 0 || n > MAX_NOMBRE - 1 || scmp(nombre, ".") == 0 || scmp(nombre, "..") == 0) {
        if (err_out) *err_out = "Nombre de carpeta no válido";
        return -1;
    }
    for (int k = 0; k < n; k++) {
        if (nombre[k] == '/' || nombre[k] == ' ') {
            if (err_out) *err_out = "El nombre no puede tener espacios ni '/'";
            return -1;
        }
    }
    if (!dir_permiso(PERM_W)) {
        if (err_out) *err_out = "Esta carpeta no permite crear elementos";
        return -1;
    }
    if (buscar(nombre, dir_actual) != -1) {
        if (err_out) *err_out = "Ya existe un archivo o carpeta con ese nombre";
        return -1;
    }
    int i = nodo_libre();
    if (i == -1) {
        if (err_out) *err_out = "Espacio lleno (máximo " MAX_NODOS_TXT " archivos/carpetas)";
        return -1;
    }
    nodos[i].tipo = NODO_DIR;
    nodos[i].padre = dir_actual;
    nodos[i].tam = 0;
    nodos[i].permisos = 0755;
    scpy(nodos[i].nombre, nombre, MAX_NOMBRE);
    marcar_sucio(i);
    return i;
}

/* ======================================================================
 *  Mejora 10 (Clase 12: archivos y directorios): Papelera de reciclaje
 *
 *  Borrar ya no destruye el archivo: el nodo solo cambia de carpeta
 *  (su campo "padre" pasa a ser la carpeta /Papelera), igual que un "mv".
 *  Los datos y los bloques de la FAT siguen intactos, por eso se puede
 *  recuperar. Recién al "vaciar" la papelera se liberan el nodo y sus
 *  bloques (liberar_nodo), como hacía antes rma.
 *
 *  ¿Dónde se recuerda de qué carpeta vino cada cosa? En el propio nodo de
 *  la carpeta Papelera. Un nodo de carpeta no usa su campo "datos" (4 KB),
 *  así que ahí se guarda un índice de texto, una línea por elemento:
 *
 *        nombre_en_papelera <TAB> nombre_original <TAB> carpeta_original
 *        tarea.txt          	   tarea.txt       	   /Colegio/Ingles
 *
 *  Es metadato del sistema de archivos guardado dentro del "inodo" de la
 *  carpeta, y se escribe en el disco junto con el resto de la tabla.
 * ====================================================================== */
#define PAP_NOMBRE "Papelera"

static int16_t papelera_id(int crear) {
    int i = buscar(PAP_NOMBRE, -1);
    if (i != -1) return nodos[i].tipo == NODO_DIR ? (int16_t)i : -1;
    if (!crear) return -1;
    i = nodo_libre();
    if (i == -1) return -1;
    nodos[i].tipo = NODO_DIR;
    nodos[i].padre = -1;
    nodos[i].tam = 0;
    nodos[i].permisos = 0755;
    nodos[i].datos[0] = '\0';                 /* índice vacío */
    scpy(nodos[i].nombre, PAP_NOMBRE, MAX_NOMBRE);
    primer_bloque[i] = SIN_BLOQUE;
    marcar_sucio(i);
    return (int16_t)i;
}

/* 1 si el nodo i está dentro de la papelera (o es la papelera) */
static int en_papelera(int i) {
    int16_t pap = papelera_id(0);
    return pap != -1 && es_descendiente((int16_t)i, pap);
}

int fs_es_papelera_o_dentro(int16_t id) {
    SECCION_CRITICA;
    if (id < 0 || id >= MAX_NODOS) return 0;
    return en_papelera(id);
}

int fs_dir_actual_es_papelera(void) {
    SECCION_CRITICA;
    int16_t pap = papelera_id(0);
    return pap != -1 && dir_actual == pap;
}

/* Lee el campo k (0, 1 o 2) de la línea del índice que empieza en "ln" */
static void pap_campo(const char *ln, int k, char *out, int max) {
    int c = 0, o = 0;
    for (int i = 0; ln[i] && ln[i] != '\n'; i++) {
        if (ln[i] == '\t') { c++; continue; }
        if (c == k && o < max - 1) out[o++] = ln[i];
    }
    out[o] = '\0';
}

/* Busca en el índice la línea del elemento "nombre". Devuelve su inicio o -1 */
static int pap_buscar_linea(int16_t pap, const char *nombre) {
    const char *d = nodos[pap].datos;
    int i = 0;
    while (d[i]) {
        char n[MAX_NOMBRE];
        pap_campo(d + i, 0, n, sizeof(n));
        if (scmp(n, nombre) == 0) return i;
        while (d[i] && d[i] != '\n') i++;
        if (d[i] == '\n') i++;
    }
    return -1;
}

static void pap_quitar_linea(int16_t pap, int ini) {
    char *d = nodos[pap].datos;
    int fin = ini;
    while (d[fin] && d[fin] != '\n') fin++;
    if (d[fin] == '\n') fin++;
    int k = ini;
    while (d[fin]) d[k++] = d[fin++];
    d[k] = '\0';
    marcar_sucio(pap);
}

/* Quita del índice las líneas cuyo elemento ya no está en la papelera */
static void pap_limpiar_indice(int16_t pap) {
    char *d = nodos[pap].datos;
    int i = 0;
    while (d[i]) {
        char n[MAX_NOMBRE];
        pap_campo(d + i, 0, n, sizeof(n));
        if (buscar(n, pap) == -1) { pap_quitar_linea(pap, i); continue; }
        while (d[i] && d[i] != '\n') i++;
        if (d[i] == '\n') i++;
    }
}

/* "nota.txt" ocupado en "dir" -> "nota_2.txt", "nota_3.txt"... */
static void nombre_libre_en(int16_t dir, const char *base, char *out) {
    scpy(out, base, MAX_NOMBRE);
    if (buscar(out, dir) == -1) return;
    int largo = slen(base), punto = -1;
    for (int k = largo - 1; k > 0; k--) if (base[k] == '.') { punto = k; break; }
    if (punto < 0) punto = largo;
    for (int n = 2; n < 100; n++) {
        char suf[4] = { '_', (char)('0' + (n >= 10 ? n / 10 : n)), (char)(n >= 10 ? '0' + n % 10 : '\0'), '\0' };
        int ls = slen(suf), lext = largo - punto;
        int cabe = MAX_NOMBRE - 1 - ls - lext;
        int corte = punto < cabe ? punto : cabe;
        int p = 0;
        for (int k = 0; k < corte; k++) out[p++] = base[k];
        for (int k = 0; suf[k]; k++) out[p++] = suf[k];
        for (int k = punto; k < largo; k++) out[p++] = base[k];
        out[p] = '\0';
        if (buscar(out, dir) == -1) return;
    }
}

/* Mueve el nodo i a la papelera. 0 = bien, -1 = error (en *err) */
static int mover_a_papelera(int i, const char **err) {
    int16_t pap = papelera_id(1);
    if (pap == -1) {
        if (err) *err = "No hay espacio para crear la Papelera (" MAX_NODOS_TXT "/" MAX_NODOS_TXT ")";
        return -1;
    }
    if (i == pap) {
        if (err) *err = "La Papelera no se borra: usa 'Vaciar papelera'";
        return -1;
    }
    char ruta[72];
    int p = 0;
    ruta_str_rec(nodos[i].padre, ruta, &p, (int)sizeof(ruta));
    ruta[p] = '\0';
    if (p == 0) { ruta[0] = '/'; ruta[1] = '\0'; }

    char nuevo[MAX_NOMBRE];
    nombre_libre_en(pap, nodos[i].nombre, nuevo);

    /* Añadir la línea al índice (si no cabe, la papelera está llena) */
    char *d = nodos[pap].datos;
    int ld = slen(d);
    int necesita = slen(nuevo) + slen(nodos[i].nombre) + slen(ruta) + 3;
    if (ld + necesita >= MAX_DATOS - 1) {
        pap_limpiar_indice(pap);
        ld = slen(d);
        if (ld + necesita >= MAX_DATOS - 1) {
            if (err) *err = "La Papelera está llena: vacíala primero";
            return -1;
        }
    }
    const char *partes[3] = { nuevo, nodos[i].nombre, ruta };
    for (int k = 0; k < 3; k++) {
        for (int c = 0; partes[k][c]; c++) d[ld++] = partes[k][c];
        d[ld++] = (k < 2) ? '\t' : '\n';
    }
    d[ld] = '\0';

    /* El "borrado": solo cambian el nombre y la carpeta padre del nodo */
    scpy(nodos[i].nombre, nuevo, MAX_NOMBRE);
    nodos[i].padre = pap;
    marcar_sucio(i);
    marcar_sucio(pap);
    audit_registrar(LOG_WARN, kernel_usuario_corto(), "PAPELERA", nuevo);
    return 0;
}

/* Borra para siempre el nodo i y todo lo que tenga dentro */
static int borrar_para_siempre(int i) {
    int n = 0;
    if (nodos[i].tipo == NODO_DIR) {
        for (int j = 0; j < MAX_NODOS; j++)
            if (nodos[j].tipo != NODO_LIBRE && nodos[j].padre == i && j != i) n += borrar_para_siempre(j);
    }
    liberar_nodo(i);   /* devuelve el nodo y sus bloques de la FAT */
    return n + 1;
}

/* Lista lo que hay en la papelera con su carpeta original */
int fs_papelera_listar(fs_papelera_item_t *out, int max_out) {
    SECCION_CRITICA;
    int16_t pap = papelera_id(0);
    if (pap == -1) return 0;
    int n = 0;
    for (int i = 0; i < MAX_NODOS && n < max_out; i++) {
        if (nodos[i].tipo == NODO_LIBRE || nodos[i].padre != pap) continue;
        fs_papelera_item_t *it = &out[n++];
        it->id = (int16_t)i;
        it->tipo = nodos[i].tipo;
        it->tam = nodos[i].tam;
        scpy(it->nombre, nodos[i].nombre, MAX_NOMBRE);
        int ln = pap_buscar_linea(pap, nodos[i].nombre);
        if (ln >= 0) {
            pap_campo(nodos[pap].datos + ln, 1, it->original, MAX_NOMBRE);
            pap_campo(nodos[pap].datos + ln, 2, it->carpeta, sizeof(it->carpeta));
        } else {
            scpy(it->original, nodos[i].nombre, MAX_NOMBRE);
            scpy(it->carpeta, "/", sizeof(it->carpeta));
        }
        it->elementos = 0;
        if (nodos[i].tipo == NODO_DIR)
            for (int j = 0; j < MAX_NODOS; j++)
                if (nodos[j].tipo != NODO_LIBRE && j != i && es_descendiente((int16_t)j, (int16_t)i)) it->elementos++;
    }
    return n;
}

/* Devuelve el elemento a su carpeta. En *destino deja la ruta final. */
int fs_papelera_restaurar(const char *nombre, char *destino, int max_dest, const char **err) {
    SECCION_CRITICA;
    if (rol_actual == ROL_INVITADO) {
        if (err) *err = "Modo Invitado: solo tienes permiso de lectura";
        return -1;
    }
    int16_t pap = papelera_id(0);
    int i = (pap == -1) ? -1 : buscar(nombre, pap);
    if (i == -1) {
        if (err) *err = "Ese elemento no está en la Papelera";
        return -1;
    }
    char original[MAX_NOMBRE], carpeta[72];
    int ln = pap_buscar_linea(pap, nombre);
    if (ln >= 0) {
        pap_campo(nodos[pap].datos + ln, 1, original, sizeof(original));
        pap_campo(nodos[pap].datos + ln, 2, carpeta, sizeof(carpeta));
    } else {
        scpy(original, nombre, MAX_NOMBRE);
        scpy(carpeta, "/", sizeof(carpeta));
    }
    if (!original[0]) scpy(original, nombre, MAX_NOMBRE);

    /* ¿Sigue existiendo la carpeta original? Si no, va a la raíz. */
    int16_t dest = -1;
    uint8_t tipo = NODO_DIR;
    int a_raiz = 0;
    if (fs_buscar_ruta(carpeta, &dest, &tipo) != 0 || tipo != NODO_DIR || en_papelera(dest)) {
        dest = -1;
        a_raiz = 1;
    }
    char final[MAX_NOMBRE];
    nombre_libre_en(dest, original, final);

    scpy(nodos[i].nombre, final, MAX_NOMBRE);
    nodos[i].padre = dest;
    marcar_sucio(i);
    if (ln >= 0) pap_quitar_linea(pap, ln);
    audit_registrar(LOG_INFO, kernel_usuario_corto(), "RESTAURAR", final);

    if (destino && max_dest > 1) {
        int p = 0;
        ruta_str_rec(dest, destino, &p, max_dest);
        if (p < max_dest - 1) destino[p++] = '/';
        for (int k = 0; final[k] && p < max_dest - 1; k++) destino[p++] = final[k];
        destino[p] = '\0';
    }
    if (err) *err = a_raiz ? "Su carpeta ya no existía: quedó en la raíz (/)" : 0;
    return 0;
}

/* Borra para siempre un elemento de la papelera (solo Administrador) */
int fs_papelera_borrar(const char *nombre, const char **err) {
    SECCION_CRITICA;
    if (rol_actual != ROL_ADMIN) {
        if (err) *err = "Solo el Administrador puede borrar para siempre";
        return -1;
    }
    int16_t pap = papelera_id(0);
    int i = (pap == -1) ? -1 : buscar(nombre, pap);
    if (i == -1) {
        if (err) *err = "Ese elemento no está en la Papelera";
        return -1;
    }
    int ln = pap_buscar_linea(pap, nombre);
    borrar_para_siempre(i);
    if (ln >= 0) pap_quitar_linea(pap, ln);
    audit_registrar(LOG_WARN, kernel_usuario_corto(), "ELIM_DEF", nombre);
    return 0;
}

/* Vacía la papelera. Devuelve cuántos nodos se liberaron (o -1) */
int fs_papelera_vaciar(const char **err) {
    SECCION_CRITICA;
    if (rol_actual != ROL_ADMIN) {
        if (err) *err = "Solo el Administrador puede vaciar la Papelera";
        return -1;
    }
    int16_t pap = papelera_id(0);
    if (pap == -1) return 0;
    int n = 0;
    for (int i = 0; i < MAX_NODOS; i++)
        if (nodos[i].tipo != NODO_LIBRE && nodos[i].padre == pap) n += borrar_para_siempre(i);
    nodos[pap].datos[0] = '\0';
    marcar_sucio(pap);
    audit_registrar(LOG_WARN, kernel_usuario_corto(), "VACIAR_PAP", "Papelera vaciada");
    return n;
}

/* Cuántos elementos (nodos) ocupa la papelera */
int fs_papelera_ocupacion(void) {
    SECCION_CRITICA;
    int16_t pap = papelera_id(0);
    if (pap == -1) return 0;
    int n = 0;
    for (int j = 0; j < MAX_NODOS; j++)
        if (nodos[j].tipo != NODO_LIBRE && j != pap && es_descendiente((int16_t)j, pap)) n++;
    return n;
}

/* Elimina "nombre" de la carpeta actual: a la papelera, o para siempre si
 * ya estaba dentro de ella. 1 = a la papelera, 2 = para siempre, -1 = error */
static int eliminar_o_papelera(int i, const char **err) {
    if (en_papelera(i)) {
        int16_t pap = papelera_id(0);
        if (i == pap) {
            if (err) *err = "La Papelera no se borra: usa 'papelera vaciar'";
            return -1;
        }
        int ln = (nodos[i].padre == pap) ? pap_buscar_linea(pap, nodos[i].nombre) : -1;
        borrar_para_siempre(i);
        if (ln >= 0) pap_quitar_linea(pap, ln);
        return 2;
    }
    return mover_a_papelera(i, err) == 0 ? 1 : -1;
}

int fs_eliminar_silencioso(const char *nombre, const char **err_out) {
    SECCION_CRITICA;
    if (rol_actual == ROL_INVITADO) {
        audit_registrar(LOG_ALERT, kernel_usuario_corto(), "DENEGADO", "Invitado intento eliminar");
        if (err_out) *err_out = "Modo Invitado: no puedes eliminar elementos";
        return -1;
    }
    if (rol_actual == ROL_USUARIO) {
        audit_registrar(LOG_ALERT, kernel_usuario_corto(), "DENEGADO", "Usuario comun intento eliminar");
        if (err_out) *err_out = "Solo el Administrador puede eliminar archivos o carpetas";
        return -1;
    }
    if (!dir_permiso(PERM_W)) {
        if (err_out) *err_out = "Esta carpeta no permite modificaciones";
        return -1;
    }
    int i = buscar(nombre, dir_actual);
    if (i == -1) {
        if (err_out) *err_out = "Elemento no encontrado";
        return -1;
    }
    if (!(nodos[i].permisos & PERM_W)) {
        if (err_out) *err_out = "Elemento protegido (sin permiso de escritura)";
        return -1;
    }
    /* Mejora 10: a la Papelera (1) o, si ya estaba en ella, para siempre (2) */
    int era_dir = (nodos[i].tipo == NODO_DIR);
    int r = eliminar_o_papelera(i, err_out);
    if (r < 0) return -1;
    audit_registrar(LOG_WARN, kernel_usuario_corto(), era_dir ? "ELIM_DIR" : "ELIM_ARCH", nombre);
    return r;
}

/* Depuración: lo llama detener() (mem.c) cuando el sistema cae por una
 * excepción. No revisa el rol: los cambios son del usuario que estaba
 * trabajando y es mejor no perderlos. */
int fs_guardado_emergencia(const char **err_out) {
    SECCION_CRITICA;
    return escribir_fs_completo(err_out);
}

int fs_save_silencioso(const char **err_out) {
    SECCION_CRITICA;
    if (rol_actual == ROL_INVITADO) {
        audit_registrar(LOG_ALERT, kernel_usuario_corto(), "DENEGADO", "Invitado intento guardar disco");
        if (err_out) *err_out = "Modo Invitado: solo lectura (no puedes guardar)";
        return -1;
    }
    if (escribir_fs_completo(err_out) != 0) return -1;
    audit_registrar(LOG_OK, kernel_usuario_corto(), "SAVE_ATA", "TIC340FS v3 persistido en disco");
    return 0;
}

int fs_fue_migrado_v1(void) {
    return fs_migrado_v1;
}

int fs_ir_a_dir(int16_t dir_id) {
    SECCION_CRITICA;
    if (dir_id == -1) { dir_actual = -1; return 0; }
    if (dir_id < 0 || dir_id >= MAX_NODOS || nodos[dir_id].tipo != NODO_DIR) return -1;
    if (!(nodos[dir_id].permisos & PERM_X)) return -1;
    dir_actual = dir_id;
    return 0;
}

static int validar_nombre_sil(const char *nombre, const char **err_out) {
    int n = slen(nombre);
    if (n == 0 || n > MAX_NOMBRE - 1 || scmp(nombre, ".") == 0 || scmp(nombre, "..") == 0) {
        if (err_out) *err_out = "Nombre inválido (1..32 caracteres)";
        return 0;
    }
    for (int k = 0; k < n; k++) {
        if (nombre[k] == '/' || nombre[k] == ' ') {
            if (err_out) *err_out = "El nombre no puede tener espacios ni '/'";
            return 0;
        }
    }
    return 1;
}

int fs_renombrar_silencioso(const char *origen, const char *nuevo_nombre, const char **err_out) {
    SECCION_CRITICA;
    if (rol_actual == ROL_INVITADO) {
        audit_registrar(LOG_ALERT, kernel_usuario_corto(), "DENEGADO", "Invitado intento renombrar");
        if (err_out) *err_out = "Modo Invitado: solo tienes permiso de lectura";
        return -1;
    }
    if (!dir_permiso(PERM_W)) {
        if (err_out) *err_out = "Esta carpeta no permite modificaciones";
        return -1;
    }
    if (!validar_nombre_sil(nuevo_nombre, err_out)) return -1;
    int src = buscar(origen, dir_actual);
    if (src == -1) {
        if (err_out) *err_out = "Elemento no encontrado";
        return -1;
    }
    if (!(nodos[src].permisos & PERM_W)) {
        if (err_out) *err_out = "Elemento protegido (sin permiso de escritura)";
        return -1;
    }
    if (scmp(origen, nuevo_nombre) == 0) return 0;
    if (buscar(nuevo_nombre, dir_actual) != -1) {
        if (err_out) *err_out = "Ya existe un elemento con ese nombre";
        return -1;
    }
    scpy(nodos[src].nombre, nuevo_nombre, MAX_NOMBRE);
    marcar_sucio(src);
    audit_registrar(LOG_INFO, kernel_usuario_corto(), "RENOMBRAR", nuevo_nombre);
    return 0;
}

int fs_copiar_silencioso(const char *origen, const char *destino, const char **err_out) {
    SECCION_CRITICA;
    if (rol_actual == ROL_INVITADO) {
        audit_registrar(LOG_ALERT, kernel_usuario_corto(), "DENEGADO", "Invitado intento copiar");
        if (err_out) *err_out = "Modo Invitado: solo tienes permiso de lectura";
        return -1;
    }
    int src = buscar(origen, dir_actual);
    if (src == -1) {
        if (err_out) *err_out = "Archivo origen no encontrado";
        return -1;
    }
    if (nodos[src].tipo != NODO_ARCH) {
        if (err_out) *err_out = "Solo se pueden copiar archivos (no carpetas)";
        return -1;
    }
    if (!(nodos[src].permisos & PERM_R)) {
        if (err_out) *err_out = "Archivo sin permiso de lectura";
        return -1;
    }

    int es_dir_dest = 0;
    int16_t dir_dest = dir_actual;
    const char *nombre_final = destino;

    if (scmp(destino, "/") == 0) {
        es_dir_dest = 1; dir_dest = -1; nombre_final = nodos[src].nombre;
    } else if (scmp(destino, "..") == 0) {
        es_dir_dest = 1; dir_dest = (dir_actual == -1) ? -1 : nodos[dir_actual].padre;
        nombre_final = nodos[src].nombre;
    } else {
        int ex = buscar(destino, dir_actual);
        if (ex != -1 && nodos[ex].tipo == NODO_DIR) {
            es_dir_dest = 1; dir_dest = (int16_t)ex; nombre_final = nodos[src].nombre;
        }
    }

    if (es_dir_dest) {
        if (dir_dest != -1 && (!(nodos[dir_dest].permisos & PERM_X) || !(nodos[dir_dest].permisos & PERM_W))) {
            if (err_out) *err_out = "Carpeta destino sin permiso de escritura";
            return -1;
        }
        if (dir_dest == dir_actual) {
            if (err_out) *err_out = "El archivo ya está en esta carpeta (elige otro nombre)";
            return -1;
        }
    } else {
        if (!dir_permiso(PERM_W)) {
            if (err_out) *err_out = "Esta carpeta no permite crear copias";
            return -1;
        }
        if (!validar_nombre_sil(destino, err_out)) return -1;
    }

    int dst = buscar(nombre_final, dir_dest);
    if (dst == src) {
        if (err_out) *err_out = "El origen y destino son el mismo archivo";
        return -1;
    }
    if (dst != -1) {
        if (nodos[dst].tipo != NODO_ARCH) {
            if (err_out) *err_out = "Ya existe una carpeta con ese nombre";
            return -1;
        }
        if (!(nodos[dst].permisos & PERM_W)) {
            if (err_out) *err_out = "El archivo destino está protegido";
            return -1;
        }
    } else {
        if (bloques_para(nodos[src].tam) > fs_bloques_libres()) {
            if (err_out) *err_out = "Disco lleno: no quedan bloques libres";
            return -1;
        }
        dst = nodo_libre();
        if (dst == -1) {
            if (err_out) *err_out = "Espacio lleno (" MAX_NODOS_TXT "/" MAX_NODOS_TXT " nodos)";
            return -1;
        }
        nodos[dst].tipo = NODO_ARCH;
        nodos[dst].padre = dir_dest;
        nodos[dst].permisos = nodos[src].permisos;
        scpy(nodos[dst].nombre, nombre_final, MAX_NOMBRE);
        nodos[dst].tam = 0;
        nodos[dst].datos[0] = '\0';
    }
    /* Mejora 6: copiar nodo + bloques */
    int largo = leer_contenido(src, 0, edit_buf, MAX_ARCHIVO - 1);
    if (escribir_contenido(dst, edit_buf, (uint32_t)largo, err_out) != 0) return -1;
    audit_registrar(LOG_INFO, kernel_usuario_corto(), "COPIAR", nombre_final);
    return 0;
}

int fs_mover_silencioso(const char *origen, const char *destino, const char **err_out) {
    SECCION_CRITICA;
    if (rol_actual == ROL_INVITADO) {
        audit_registrar(LOG_ALERT, kernel_usuario_corto(), "DENEGADO", "Invitado intento mover");
        if (err_out) *err_out = "Modo Invitado: solo tienes permiso de lectura";
        return -1;
    }
    if (!dir_permiso(PERM_W)) {
        if (err_out) *err_out = "Esta carpeta no permite mover elementos";
        return -1;
    }
    int src = buscar(origen, dir_actual);
    if (src == -1) {
        if (err_out) *err_out = "Elemento no encontrado";
        return -1;
    }
    if (!(nodos[src].permisos & PERM_W)) {
        if (err_out) *err_out = "Elemento protegido (sin permiso de escritura)";
        return -1;
    }

    int16_t dir_dest = dir_actual;
    if (scmp(destino, "/") == 0) {
        dir_dest = -1;
    } else if (scmp(destino, "..") == 0) {
        dir_dest = (dir_actual == -1) ? -1 : nodos[dir_actual].padre;
    } else {
        int ex = buscar(destino, dir_actual);
        if (ex == -1 || nodos[ex].tipo != NODO_DIR) {
            if (err_out) *err_out = "La carpeta destino no existe";
            return -1;
        }
        dir_dest = (int16_t)ex;
    }

    if (dir_dest == dir_actual) {
        if (err_out) *err_out = "El elemento ya está en esa carpeta";
        return -1;
    }
    if (nodos[src].tipo == NODO_DIR && es_descendiente(dir_dest, (int16_t)src)) {
        if (err_out) *err_out = "No puedes mover una carpeta dentro de sí misma";
        return -1;
    }
    if (dir_dest != -1 && (!(nodos[dir_dest].permisos & PERM_X) || !(nodos[dir_dest].permisos & PERM_W))) {
        if (err_out) *err_out = "Carpeta destino sin permiso de escritura";
        return -1;
    }
    if (buscar(nodos[src].nombre, dir_dest) != -1) {
        if (err_out) *err_out = "Ya existe un elemento con ese nombre en el destino";
        return -1;
    }

    nodos[src].padre = dir_dest;
    marcar_sucio(src);
    audit_registrar(LOG_INFO, kernel_usuario_corto(), "MOVER", nodos[src].nombre);
    return 0;
}

static void find_hits_rec(int16_t padre, const char *patron, fs_find_hit_t *out, int *cnt, int max_out) {
    for (int i = 0; i < MAX_NODOS && *cnt < max_out; i++) {
        if (nodos[i].tipo == NODO_LIBRE || nodos[i].padre != padre) continue;

        int hit_nom = contiene_ci(nodos[i].nombre, patron);
        int hit_cnt = (!hit_nom && nodos[i].tipo == NODO_ARCH &&
                       (nodos[i].permisos & PERM_R) && archivo_contiene(i, patron));

        if (hit_nom || hit_cnt) {
            fs_find_hit_t *h = &out[*cnt];
            h->id = (int16_t)i;
            h->padre = nodos[i].padre;
            h->tipo = nodos[i].tipo;
            h->por_contenido = hit_cnt ? 1 : 0;
            scpy(h->nombre, nodos[i].nombre, MAX_NOMBRE);
            int p = 0;
            ruta_str_rec((int16_t)i, h->ruta, &p, (int)sizeof(h->ruta));
            h->ruta[p] = '\0';
            (*cnt)++;
        }

        if (nodos[i].tipo == NODO_DIR &&
            (nodos[i].permisos & PERM_R) && (nodos[i].permisos & PERM_X)) {
            find_hits_rec((int16_t)i, patron, out, cnt, max_out);
        }
    }
}

int fs_buscar_resultados(const char *patron, fs_find_hit_t *out, int max_out) {
    SECCION_CRITICA;
    if (!patron || !patron[0] || max_out <= 0) return 0;
    int cnt = 0;
    find_hits_rec(-1, patron, out, &cnt, max_out);
    return cnt;
}

int fs_tiene_prefs_guardadas(void) {
    return prefs_cargadas;
}

void fs_obtener_prefs(uint8_t *kbd, int8_t *tz, uint8_t *tema) {
    SECCION_CRITICA;
    if (kbd) *kbd = pref_kbd_mem;
    if (tz) *tz = pref_tz_mem;
    if (tema) *tema = pref_tema_mem;
}

/* Mejora 13: ¿el usuario número idx (0..7) ya vio el tutorial? */
int fs_tutorial_visto(int idx) {
    SECCION_CRITICA;
    if (idx < 0 || idx > 7) return 1;
    return (tutorial_mask_mem >> idx) & 1u;
}

/* Enciende su bit y, si hay disco, escribe el superbloque al instante
 * (igual que las preferencias: no toca los archivos). */
void fs_marcar_tutorial_visto(int idx) {
    SECCION_CRITICA;
    if (idx < 0 || idx > 7) return;
    tutorial_mask_mem |= (uint8_t)(1u << idx);
    if (fs_disco_st == 0 && !fs_migrado_v1 && !fs_es_v2) {
        llenar_superbloque_v3(checksum_disco, checksum_bloques_disco);
        ata_write_sector(1u, sec_buf);
    }
}

int fs_guardar_prefs(uint8_t kbd, int8_t tz, uint8_t tema) {
    SECCION_CRITICA;
    pref_kbd_mem  = (kbd <= 2) ? kbd : 0;
    pref_tz_mem   = (tz >= -12 && tz <= 12) ? tz : 0;
    pref_tema_mem = (tema <= 2) ? tema : 0;
    prefs_cargadas = 1;

    /* Si ya hay un disco formateado en v2, persistir LBA 1 al instante sin tocar los datos */
    if (fs_disco_st == 0 && !fs_migrado_v1 && !fs_es_v2) {
        llenar_superbloque_v3(checksum_disco, checksum_bloques_disco);
        if (ata_write_sector(1u, sec_buf) == 0) return 0;
        return -1;
    }
    return 1; /* guardado en RAM; se persistira en disco al ejecutar save / G */
}

int fs_leer_raiz_archivo(const char *nombre, char *out, int max_len) {
    SECCION_CRITICA;
    int i = buscar(nombre, -1);
    if (i == -1 || nodos[i].tipo != NODO_ARCH) return -1;
    if (!(nodos[i].permisos & PERM_R)) return -2;
    return leer_todo(i, out, max_len);   /* Mejora 6: nodo + bloques */
}

int fs_guardar_raiz_archivo(const char *nombre, const char *contenido, const char **err_out) {
    SECCION_CRITICA;
    if (rol_actual == ROL_INVITADO) {
        audit_registrar(LOG_ALERT, kernel_usuario_corto(), "DENEGADO", "Invitado intento guardar app");
        if (err_out) *err_out = "Modo Invitado: solo tienes permiso de lectura";
        return -1;
    }
    if (!validar_nombre_sil(nombre, err_out)) return -1;
    int idx = buscar(nombre, -1);
    int nuevo = 0;
    if (idx != -1) {
        if (nodos[idx].tipo != NODO_ARCH) {
            if (err_out) *err_out = "Existe una carpeta con ese nombre en la raíz";
            return -1;
        }
        if (!(nodos[idx].permisos & PERM_W)) {
            if (err_out) *err_out = "Archivo protegido sin permiso de escritura";
            return -1;
        }
    } else {
        idx = nodo_libre();
        if (idx == -1) {
            if (err_out) *err_out = "Espacio lleno en TIC340FS (" MAX_NODOS_TXT "/" MAX_NODOS_TXT ")";
            return -1;
        }
        nodos[idx].tipo = NODO_ARCH;
        nodos[idx].padre = -1;
        nodos[idx].permisos = 0644;
        scpy(nodos[idx].nombre, nombre, MAX_NOMBRE);
        nodos[idx].tam = 0;
        nodos[idx].datos[0] = '\0';
        nuevo = 1;
    }
    return poner_texto(idx, nuevo, contenido, err_out);
}

/* ==================== Módulo 11: acceso para el servidor web ====================
 * El servidor web (servidor_web.c) no usa la "carpeta actual" del usuario:
 * cada dirección que pide el navegador es una ruta completa desde la raíz,
 * por ejemplo "/Prueba.html" o "/web/estilos.css". Estas funciones recorren
 * el árbol de nodos de TIC340FS (campo padre) para encontrar el archivo. */

/* Busca una ruta absoluta. La raíz se devuelve como id -1 y tipo NODO_DIR.
 * Devuelve 0 si existe, -1 si no existe. Ignora "/" repetidas. */
int fs_buscar_ruta(const char *ruta, int16_t *id_out, uint8_t *tipo_out) {
    SECCION_CRITICA;
    int16_t actual = -1;                 /* empezamos en la raíz */
    uint8_t tipo = NODO_DIR;
    char parte[MAX_NOMBRE];
    int k = 0;
    while (1) {
        char c = *ruta;
        if (c == '/' || c == '\0') {
            if (k > 0) {                 /* terminó un nombre: bajar un nivel */
                parte[k] = '\0';
                if (tipo != NODO_DIR) return -1;     /* "archivo/otra" no existe */
                int i = buscar(parte, actual);
                if (i == -1) return -1;
                actual = (int16_t)i;
                tipo = nodos[i].tipo;
                k = 0;
            }
            if (c == '\0') break;
        } else {
            if (k >= MAX_NOMBRE - 1) return -1;      /* nombre demasiado largo */
            parte[k++] = c;
        }
        ruta++;
    }
    if (id_out) *id_out = actual;
    if (tipo_out) *tipo_out = tipo;
    return 0;
}

/* Datos de un archivo (solo lectura). Devuelve NULL si el id no es archivo. */
int fs_info_nodo(int16_t id, uint32_t *tam, uint16_t *permisos) {
    SECCION_CRITICA;
    if (id < 0 || id >= MAX_NODOS || nodos[id].tipo != NODO_ARCH) return -1;
    if (tam) *tam = nodos[id].tam;
    if (permisos) *permisos = nodos[id].permisos;
    return 0;
}

/* Mejora 6: el servidor web lee los archivos por partes (pueden ser de
 * hasta 32 KB y no caben enteros en sus búferes). */
int fs_leer_nodo(int16_t id, uint32_t desde, char *out, int max) {
    SECCION_CRITICA;
    if (id < 0 || id >= MAX_NODOS || nodos[id].tipo != NODO_ARCH) return -1;
    return leer_contenido(id, desde, out, max);
}

/* Mejora 6, comando: bloques [archivo]
 * Sin archivo: mapa de la FAT (qué bloques están libres y usados).
 * Con archivo: su cadena de bloques, como en la clase: 5 -> 8 -> 9 -> FIN */
void fs_cmd_bloques(const char *nombre) {
    SECCION_CRITICA;
    while (*nombre == ' ') nombre++;
    int libres = fs_bloques_libres();
    if (!*nombre) {
        kset_color(0x0D); kprint("=== Bloques de TIC340FS (FAT) ===\n");
        kset_color(0x07);
        kprint("  Cada bloque: 512 B (1 sector). Total: "); kprint_dec(FS_NUM_BLOQUES);
        kprint("  |  usados: "); kprint_dec((uint32_t)(FS_NUM_BLOQUES - libres));
        kprint("  |  libres: "); kprint_dec((uint32_t)libres); kprint("\n");
        kprint("  Mapa (cada signo = 8 bloques; '#' lleno, '+' a medias, '.' libre):\n  ");
        for (int g = 0; g < FS_NUM_BLOQUES / 8; g++) {
            int u = 0;
            for (int b = g * 8; b < g * 8 + 8; b++) if (fat[b] != FAT_LIBRE) u++;
            kset_color(u == 8 ? 0x0C : (u > 0 ? 0x0E : 0x0A));
            kputc(u == 8 ? '#' : (u > 0 ? '+' : '.'));
            if ((g + 1) % 64 == 0) kprint("\n  ");
        }
        kset_color(0x07);
        kprint("\n  Archivos que usan bloques:\n");
        int alguno = 0;
        for (int i = 0; i < MAX_NODOS; i++) {
            if (nodos[i].tipo != NODO_ARCH || primer_bloque[i] == SIN_BLOQUE) continue;
            alguno = 1;
            kprint("    "); kprint_pad(nodos[i].nombre, 24);
            kprint_dec(nodos[i].tam); kprint(" bytes, ");
            kprint_dec((uint32_t)bloques_de(i)); kprint(" bloque(s)\n");
        }
        if (!alguno) kprint("    (ninguno: todos caben dentro de su nodo de 4 KB)\n");
        kprint("  Uso: bloques <archivo>  -> muestra su cadena en la FAT\n");
        return;
    }
    int i = buscar(nombre, dir_actual);
    if (i == -1 || nodos[i].tipo != NODO_ARCH) {
        kprint("Error: archivo no encontrado.\n");
        return;
    }
    kset_color(0x0D); kprint("=== Cadena de bloques de "); kprint(nombre); kprint(" ===\n");
    kset_color(0x07);
    kprint("  Tamaño: "); kprint_dec(nodos[i].tam); kprint(" bytes  =  ");
    uint32_t en_nodo = nodos[i].tam < FS_EN_NODO ? nodos[i].tam : FS_EN_NODO;
    kprint_dec(en_nodo); kprint(" en el nodo #"); kprint_dec((uint32_t)i);
    int nb = bloques_de(i);
    if (nb == 0) { kprint("\n  No usa bloques extra (cabe dentro del nodo).\n"); return; }
    kprint(" + "); kprint_dec(nodos[i].tam - FS_EN_NODO); kprint(" en ");
    kprint_dec((uint32_t)nb); kprint(" bloque(s)\n");
    kprint("  primer_bloque[#"); kprint_dec((uint32_t)i); kprint("] = ");
    kprint_dec(primer_bloque[i]); kprint("\n  Cadena: ");
    kset_color(0x0F);
    uint16_t b = primer_bloque[i];
    int col = 10, guarda = 0;
    while (b < FS_NUM_BLOQUES && guarda++ <= FS_NUM_BLOQUES) {
        kprint_dec(b);
        kprint(" -> ");
        col += 8;
        if (fat[b] == FAT_FIN) break;
        b = fat[b];
        if (col > 68) { kprint("\n          "); col = 10; }
    }
    kset_color(0x0A); kprint("FIN\n");
    uint32_t ultimo = (nodos[i].tam - FS_EN_NODO) % FS_BLOQUE;
    kset_color(0x07);
    if (ultimo) {
        kprint("  El último bloque usa "); kprint_dec(ultimo); kprint(" de 512 B (fragmentación interna: ");
        kprint_dec(FS_BLOQUE - ultimo); kprint(" B sin usar).\n");
    }
    kprint("  En disco: bloque b = LBA "); kprint_dec(LBA_BLOQUES); kprint(" + b\n");
}

/* Hijos de una carpeta (padre = -1 es la raíz): primero carpetas, luego archivos */
int fs_listar_hijos(int16_t padre, fs_item_t *out, int max_out) {
    SECCION_CRITICA;
    int n = 0;
    for (int fase = 0; fase < 2; fase++) {
        uint8_t tipo_busc = (fase == 0) ? NODO_DIR : NODO_ARCH;
        for (int i = 0; i < MAX_NODOS && n < max_out; i++) {
            if (nodos[i].tipo == tipo_busc && nodos[i].padre == padre) {
                out[n].id = (int16_t)i;
                out[n].tipo = nodos[i].tipo;
                out[n].permisos = nodos[i].permisos;
                out[n].tam = nodos[i].tam;
                scpy(out[n].nombre, nodos[i].nombre, MAX_NOMBRE);
                n++;
            }
        }
    }
    return n;
}

/* Ruta completa de un nodo ("/web/Prueba.html") */
void fs_ruta_de_nodo(int16_t id, char *out, int max_len) {
    SECCION_CRITICA;
    if (!out || max_len < 2) return;
    if (id < 0) { out[0] = '/'; out[1] = '\0'; return; }
    int pos = 0;
    ruta_str_rec(id, out, &pos, max_len);
    out[pos] = '\0';
}

/* Busca en TODO el disco los archivos que terminan en "ext" (por ejemplo
 * ".html"), sin importar mayúsculas. Guarda sus ids y devuelve cuántos hay. */
int fs_archivos_con_extension(const char *ext, int16_t *ids, int max_out) {
    SECCION_CRITICA;
    int le = slen(ext), n = 0;
    for (int i = 0; i < MAX_NODOS && n < max_out; i++) {
        if (nodos[i].tipo != NODO_ARCH) continue;
        int ln = slen(nodos[i].nombre);
        if (ln < le) continue;
        int igual = 1;
        for (int k = 0; k < le; k++) {
            char a = nodos[i].nombre[ln - le + k], b = ext[k];
            if (a >= 'A' && a <= 'Z') a = (char)(a + 32);
            if (b >= 'A' && b <= 'Z') b = (char)(b + 32);
            if (a != b) { igual = 0; break; }
        }
        if (igual) ids[n++] = (int16_t)i;
    }
    return n;
}

/* Carpeta que contiene a un nodo (-1 = raíz) */
int16_t fs_padre_de_nodo(int16_t id) {
    SECCION_CRITICA;
    if (id < 0 || id >= MAX_NODOS || nodos[id].tipo == NODO_LIBRE) return -1;
    return nodos[id].padre;
}

/* Carpeta en la que está parado el usuario (-1 = raíz) */
int16_t fs_dir_actual_id(void) { return dir_actual; }

/* ==================== Mejora 7: acceso para la base de datos ====================
 * La mini base de datos (basedatos.c) guarda cada tabla como un archivo de
 * texto dentro de la carpeta /bd. Estas funciones trabajan en una carpeta
 * dada, sin cambiar la carpeta actual del usuario. */

/* Devuelve el id de la carpeta /<nombre> (la crea si crear = 1), o -1. */
int16_t fs_dir_raiz(const char *nombre, int crear, const char **err_out) {
    SECCION_CRITICA;
    int i = buscar(nombre, -1);
    if (i != -1) {
        if (nodos[i].tipo != NODO_DIR) {
            if (err_out) *err_out = "Hay un archivo con ese nombre en la raíz";
            return -1;
        }
        return (int16_t)i;
    }
    if (!crear) return -1;
    if (rol_actual == ROL_INVITADO) {
        if (err_out) *err_out = "Modo Invitado: solo tienes permiso de lectura";
        return -1;
    }
    i = nodo_libre();
    if (i == -1) {
        if (err_out) *err_out = "Sin nodos libres en TIC340FS (" MAX_NODOS_TXT "/" MAX_NODOS_TXT ")";
        return -1;
    }
    nodos[i].tipo = NODO_DIR;
    nodos[i].padre = -1;
    nodos[i].tam = 0;
    nodos[i].permisos = 0755;
    scpy(nodos[i].nombre, nombre, MAX_NOMBRE);
    marcar_sucio(i);
    return (int16_t)i;
}

/* Lee el archivo 'nombre' de la carpeta 'dir'. Devuelve bytes o -1. */
int fs_leer_en_dir(int16_t dir, const char *nombre, char *out, int max_len) {
    SECCION_CRITICA;
    int i = buscar(nombre, dir);
    if (i == -1 || nodos[i].tipo != NODO_ARCH) return -1;
    if (!(nodos[i].permisos & PERM_R)) return -2;
    return leer_todo(i, out, max_len);
}

/* Crea o reemplaza el archivo 'nombre' en la carpeta 'dir' de una sola vez */
int fs_guardar_en_dir(int16_t dir, const char *nombre, const char *texto, const char **err_out) {
    SECCION_CRITICA;
    if (rol_actual == ROL_INVITADO) {
        if (err_out) *err_out = "Modo Invitado: solo tienes permiso de lectura";
        return -1;
    }
    if (!validar_nombre_sil(nombre, err_out)) return -1;
    if (dir != -1 && !(nodos[dir].permisos & PERM_W)) {
        if (err_out) *err_out = "La carpeta no permite escritura";
        return -1;
    }
    int idx = buscar(nombre, dir);
    int nuevo = 0;
    if (idx != -1) {
        if (nodos[idx].tipo != NODO_ARCH) {
            if (err_out) *err_out = "Ya existe una carpeta con ese nombre";
            return -1;
        }
        if (!(nodos[idx].permisos & PERM_W)) {
            if (err_out) *err_out = "Archivo protegido sin permiso de escritura";
            return -1;
        }
    } else {
        idx = nodo_libre();
        if (idx == -1) {
            if (err_out) *err_out = "Sin nodos libres en TIC340FS (" MAX_NODOS_TXT "/" MAX_NODOS_TXT ")";
            return -1;
        }
        nodos[idx].tipo = NODO_ARCH;
        nodos[idx].padre = dir;
        nodos[idx].permisos = 0644;
        scpy(nodos[idx].nombre, nombre, MAX_NOMBRE);
        nodos[idx].tam = 0;
        nodos[idx].datos[0] = '\0';
        nuevo = 1;
    }
    return poner_texto(idx, nuevo, texto, err_out);
}

/* Borra el archivo 'nombre' de la carpeta 'dir' (solo Administrador) */
int fs_borrar_en_dir(int16_t dir, const char *nombre, const char **err_out) {
    SECCION_CRITICA;
    if (rol_actual != ROL_ADMIN) {
        if (err_out) *err_out = "Solo el Administrador puede borrar tablas";
        return -1;
    }
    int i = buscar(nombre, dir);
    if (i == -1 || nodos[i].tipo != NODO_ARCH) {
        if (err_out) *err_out = "No existe";
        return -1;
    }
    if (!(nodos[i].permisos & PERM_W)) {
        if (err_out) *err_out = "Archivo protegido sin permiso de escritura";
        return -1;
    }
    liberar_nodo(i);
    audit_registrar(LOG_WARN, kernel_usuario_corto(), "ELIM_ARCH", nombre);
    return 0;
}
