/*
 * Módulo 11: Servidor web de ArgosOS
 *
 * Idea: guardar una página (Prueba.html + estilos.css + script.js) dentro de
 * TIC340FS y verla en el navegador de Windows, fuera de la máquina virtual.
 *
 *   Navegador de Windows                    ArgosOS (máquina virtual)
 *   http://localhost:47880/Prueba.html      servidor web en el puerto 80
 *            |                                        ^
 *            +--> VirtualBox (NAT) reenvía ----------+
 *                 47880 de Windows -> 80 de ArgosOS
 *
 * Hasta ahora ArgosOS solo era CLIENTE (él pedía páginas a la pasarela).
 * Aquí hace de SERVIDOR: se queda esperando conexiones en el puerto 80.
 *
 * Partes:
 *   1. TCP del lado servidor (varias conexiones a la vez, porque el navegador
 *      pide el HTML, el CSS y el JS casi al mismo tiempo):
 *        SYN -> SYN+ACK -> ACK   (saludo de tres pasos)
 *        llega "GET /Prueba.html HTTP/1.1" -> se arma la respuesta
 *        se envía en segmentos de hasta MSS bytes; si no llega el ACK en
 *        1 segundo, se reenvía desde el último byte confirmado
 *        FIN -> ACK  (cierre)
 *   2. HTTP: se lee la ruta, se busca el archivo en TIC340FS y se responde
 *      200 (encontrado), 404 (no existe), 403 (sin permiso r) o 405.
 *   3. Texto: el teclado de ArgosOS guarda las tildes en 1 byte (código VGA,
 *      CP437). El navegador espera UTF-8, así que se convierten al enviar.
 *   4. Pantalla: muestra la dirección que hay que abrir en Windows y la lista
 *      de peticiones atendidas. ESC apaga el servidor.
 *
 * Mejora 8 (Clase 13: procesos y concurrencia): el servidor ya no necesita
 * su pantalla abierta. Con la tecla F (o "servidor fondo") queda como un
 * PROCESO EN SEGUNDO PLANO (como nginx o un "demonio" de Linux): aparece en
 * "ps" con su PID y su estado, y atiende al navegador mientras el usuario
 * sigue usando ArgosOS. ArgosOS tiene una sola CPU y no reparte el tiempo
 * con el reloj, así que se usa multitarea COOPERATIVA (planificación no
 * apropiativa, Clase 14): cada vez que el
 * programa de primer plano espera (una tecla, un tic), reloj_hlt() le da un
 * turno al servidor antes de dormir la CPU. Ver tarea_fondo().
 *
 * Mejora 16 (Clases 11 y 12): ahora también RECIBE archivos. En la página
 * http://localhost:47880/subir hay un botón "Subir archivo"; el navegador
 * manda el archivo con el método PUT de HTTP ("guarda esto en esta ruta")
 * y ArgosOS lo escribe en TIC340FS. Ver la PARTE 5.
 */
#include <stdint.h>
#include "servidor_web.h"
#include "net.h"
#include "fs.h"
#include "reloj.h"
#include "teclado.h"
#include "audit.h"
#include "proc.h"
#include "basedatos.h"
#include "recordatorio.h"

extern void kprint(const char *s);
extern void kprint_dec(uint32_t v);
extern void kset_color(uint8_t c);
extern void kclear(void);
extern void kvga_texto_en(int x, int y, uint8_t color, const char *s);
extern void kvga_dibujar_caja(int x0, int y0, int ancho, int alto, uint8_t fondo, uint8_t borde);
extern void kvga_barra_titulo(const char *t);
extern void kvga_limpiar_area(int y_ini, int y_fin, uint8_t color);
extern void kset_cursor(int x, int y);
extern void kvga_cursor_visible(int vis);
extern uint8_t kcol_fondo(void);
extern uint8_t kcol_barra(void);
extern uint8_t kcol_caja(void);
extern uint8_t kcol_borde(void);
extern uint8_t kcol_caja_tit(void);
extern uint8_t kcol_caja_ten(void);
extern uint8_t kcol_acento(void);
extern uint8_t kcol_ok(void);
extern uint8_t kcol_aviso(void);
extern uint8_t kcol_tenue(void);
extern uint8_t kcol_dato(void);
extern const char *kernel_usuario_corto(void);
extern int kernel_sesion_abierta(void);

#define TCP_FIN   0x01
#define TCP_SYN   0x02
#define TCP_RST   0x04
#define TCP_PSH   0x08
#define TCP_ACK   0x10

#define MAX_CONEX     8        /* conexiones a la vez (Chrome abre hasta 6) */
#define PET_MAX       4096     /* bytes de la petición que se guardan */
#define RESP_MAX      24576    /* cabecera + página armada en UTF-8 */
#define CUERPO_MAX    (RESP_MAX - 512)   /* se reservan 512 B para la cabecera */
#define SUBIDA_MAX    65536    /* Mejora 16: bytes de un archivo que llega (UTF-8) */
#define SUBIDA_TOPE   1048576  /* más que esto ni se recibe: se rechaza de una vez */
#define MI_VENTANA    4096     /* ventana TCP que anunciamos */
#define T_REENVIO     100      /* tics (1 s) sin ACK -> reenviar */
#define MAX_REENVIOS  6
#define T_INACTIVA    1000     /* tics (10 s) sin actividad -> liberar */

/* ---------- Estados de una conexión (máquina de estados de TCP) ---------- */
enum {
    C_LIBRE = 0,      /* la casilla de la tabla está vacía */
    C_SYN_RECIBIDO,   /* llegó SYN, enviamos SYN+ACK, esperamos el ACK */
    C_ABIERTA,        /* conexión establecida, esperando la petición */
    C_SUBIENDO,       /* Mejora 16: llegó un PUT, faltan bytes del archivo */
    C_RESPONDIENDO    /* enviando la respuesta y luego FIN */
};

typedef struct {
    int      estado;
    uint32_t ip;           /* IP y puerto del navegador (vía NAT: 10.0.2.2) */
    uint16_t puerto;
    uint32_t iss;          /* nuestro número de secuencia inicial */
    uint32_t snd_una;      /* primer byte enviado y aún no confirmado */
    uint32_t snd_nxt;      /* siguiente byte a enviar */
    uint32_t rcv_nxt;      /* siguiente byte que esperamos del navegador */
    uint16_t mss;          /* tamaño máximo de segmento del otro lado */
    uint16_t ventana_rem;  /* cuántos bytes acepta el otro lado */
    int      fin_enviado;
    int      fin_recibido;
    int      reenvios;
    uint32_t t_envio;      /* tic del último envío (para reenviar) */
    uint32_t t_actividad;  /* tic del último paquete (para liberar) */
    char     pet[PET_MAX];
    int      pet_len;
    char     resp[RESP_MAX];
    int      resp_len;     /* bytes totales de la respuesta (cabecera + cuerpo) */
    /* Mejora 6: un archivo de TIC340FS (hasta 32 KB) no se copia entero a
     * resp: se manda la cabecera desde resp y el cuerpo se va leyendo del
     * archivo por partes, segmento a segmento. */
    int16_t  arch_id;      /* -1 = el cuerpo está en resp */
    uint32_t arch_tam;     /* bytes del archivo en TIC340FS */
    int      cab_len;      /* bytes de la cabecera en resp */
    /* Mejora 16: archivo que está llegando con PUT */
    uint32_t sub_total;    /* Content-Length: bytes que va a mandar */
    uint32_t sub_llegaron; /* bytes que ya llegaron */
} conexion_t;

static conexion_t conex[MAX_CONEX];
static int        servidor_activo = 0;
/* Mejora 8: proceso en segundo plano */
static int        en_servidor = 0;      /* 1 = el código del servidor ya está corriendo */
static int        slot_pcb = -1;        /* su lugar en la tabla de procesos (ps) */
static uint32_t   turnos_con_trabajo = 0;
static uint32_t   pid_servidor = 0;

/* ---------- Registro de peticiones (para la pantalla) ---------- */
#define REG_MAX 9
typedef struct {
    char     hora[9];
    char     metodo[5];
    char     ruta[44];
    int      codigo;
    uint32_t bytes;
} registro_t;
static registro_t registro[REG_MAX];
static int        reg_num = 0;
static uint32_t   total_peticiones = 0;
static uint32_t   total_bytes = 0;
static int        cambios = 1;          /* 1 = redibujar la pantalla */

/* ---------- Utilidades ---------- */
static int w_len(const char *s) { int n = 0; while (s[n]) n++; return n; }

static void w_cpy(char *d, const char *s, int max) {
    int i = 0;
    while (s[i] && i < max - 1) { d[i] = s[i]; i++; }
    d[i] = '\0';
}

static int w_igual(const char *a, const char *b) {
    while (*a && *b) { if (*a++ != *b++) return 0; }
    return *a == *b;
}

static char w_min(char c) { return (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c; }

/* ¿El nombre termina en "ext"? (sin importar mayúsculas) */
static int termina_en(const char *s, const char *ext) {
    int ls = w_len(s), le = w_len(ext);
    if (ls < le) return 0;
    for (int i = 0; i < le; i++)
        if (w_min(s[ls - le + i]) != w_min(ext[i])) return 0;
    return 1;
}

static void w_u32_str(uint32_t v, char *out) {
    char tmp[12]; int n = 0;
    do { tmp[n++] = (char)('0' + v % 10); v /= 10; } while (v);
    int k = 0;
    while (n) out[k++] = tmp[--n];
    out[k] = '\0';
}

/* Comparaciones de números de secuencia que dan la vuelta (2^32 -> 0) */
static int seq_mayor(uint32_t a, uint32_t b)       { return (int32_t)(a - b) > 0; }
static int seq_menor_igual(uint32_t a, uint32_t b) { return (int32_t)(a - b) <= 0; }

static uint32_t leer32(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}
static uint16_t leer16(const uint8_t *p) { return (uint16_t)((p[0] << 8) | p[1]); }

/* ---------- Tildes: código VGA de ArgosOS (1 byte) <-> UTF-8 (2 bytes) ----------
 * Misma tabla que usan teclado.c y kernel.c. */
static const uint8_t tabla_vga[]  = { 0xA0, 0x82, 0xA1, 0xA2, 0xA3, 0x9B, 0x90, 0x9C, 0x9D, 0x9E,
                                      0x81, 0x9A, 0xA4, 0xA5, 0xA8, 0xAD, 0xF8, 0xA7, 0xA6 };
static const uint8_t tabla_u8a[]  = { 0xC3, 0xC3, 0xC3, 0xC3, 0xC3, 0xC3, 0xC3, 0xC3, 0xC3, 0xC3,
                                      0xC3, 0xC3, 0xC3, 0xC3, 0xC2, 0xC2, 0xC2, 0xC2, 0xC2 };
static const uint8_t tabla_u8b[]  = { 0xA1, 0xA9, 0xAD, 0xB3, 0xBA, 0x81, 0x89, 0x8D, 0x93, 0x9A,
                                      0xBC, 0x9C, 0xB1, 0x91, 0xBF, 0xA1, 0xB0, 0xBA, 0xAA };
#define TABLA_N ((int)sizeof(tabla_vga))

/* Copia texto de TIC340FS a UTF-8. Si el archivo ya trae UTF-8 (C2/C3 + byte
 * de continuación) se deja igual. Devuelve los bytes escritos. */
static int vga_a_utf8(const char *src, int n, char *out, int max) {
    int o = 0;
    for (int i = 0; i < n && o < max; i++) {
        uint8_t c = (uint8_t)src[i];
        if (c < 0x80) { out[o++] = (char)c; continue; }
        if ((c == 0xC2 || c == 0xC3) && i + 1 < n && (((uint8_t)src[i + 1]) & 0xC0) == 0x80) {
            if (o + 2 > max) break;
            out[o++] = (char)c; out[o++] = src[++i];
            continue;
        }
        int k = 0;
        while (k < TABLA_N && tabla_vga[k] != c) k++;
        if (k < TABLA_N) {
            if (o + 2 > max) break;
            out[o++] = (char)tabla_u8a[k]; out[o++] = (char)tabla_u8b[k];
        } else {
            out[o++] = '?';
        }
    }
    return o;
}

/* Al revés: UTF-8 -> código VGA (para nombres que llegan en la dirección y
 * para crear la página de ejemplo con tildes). Trabaja en el mismo búfer. */
static void utf8_a_vga_str(char *s) {
    uint8_t *r = (uint8_t *)s, *w = (uint8_t *)s;
    while (*r) {
        if ((r[0] == 0xC2 || r[0] == 0xC3) && (r[1] & 0xC0) == 0x80) {
            uint8_t ch = '?';
            for (int k = 0; k < TABLA_N; k++)
                if (tabla_u8a[k] == r[0] && tabla_u8b[k] == r[1]) { ch = tabla_vga[k]; break; }
            *w++ = ch; r += 2;
        } else {
            *w++ = *r++;
        }
    }
    *w = '\0';
}

/* ---------- Mejora 6: cuerpo leído del archivo por partes ----------
 * Pasa el archivo a UTF-8 (las mismas reglas que vga_a_utf8) y copia en
 * 'out' solo los bytes de salida que van de 'desde' a 'desde + max'.
 * Si out es NULL solo cuenta: así se calcula el Content-Length. */
static char     lect[512];          /* ventana del archivo ya leída */
static uint32_t lect_ini = 0;
static int      lect_n = 0;

static int byte_arch(int16_t id, uint32_t pos) {
    if (pos < lect_ini || pos >= lect_ini + (uint32_t)lect_n) {
        lect_n = fs_leer_nodo(id, pos, lect, sizeof(lect));
        lect_ini = pos;
        if (lect_n <= 0) { lect_n = 0; return -1; }
    }
    return (uint8_t)lect[pos - lect_ini];
}

static uint32_t utf8_de_archivo(int16_t id, uint32_t tam, uint32_t desde, char *out, int max) {
    uint32_t o = 0;          /* posición en la salida UTF-8 */
    int n = 0;               /* bytes copiados a out */
    lect_n = 0;              /* leer de nuevo (el archivo pudo cambiar) */
    for (uint32_t i = 0; i < tam; i++) {
        if (out && (n >= max)) break;
        int c = byte_arch(id, i);
        if (c < 0) break;
        uint8_t sal[2];
        int k = 0;
        if (c < 0x80) sal[k++] = (uint8_t)c;
        else {
            int sig = (i + 1 < tam) ? byte_arch(id, i + 1) : -1;
            if ((c == 0xC2 || c == 0xC3) && sig >= 0 && (sig & 0xC0) == 0x80) {
                sal[k++] = (uint8_t)c; sal[k++] = (uint8_t)sig; i++;     /* ya era UTF-8 */
            } else {
                int t = 0;
                while (t < TABLA_N && tabla_vga[t] != c) t++;
                if (t < TABLA_N) { sal[k++] = tabla_u8a[t]; sal[k++] = tabla_u8b[t]; }
                else sal[k++] = '?';
            }
        }
        for (int j = 0; j < k; j++, o++) {
            if (out && o >= desde && n < max) out[n++] = (char)sal[j];
        }
    }
    return out ? (uint32_t)n : o;
}

/* ======================================================================
 *  PARTE 1: TCP del lado del servidor
 * ====================================================================== */

static conexion_t *subida_de = 0;   /* Mejora 16: conexión que está usando el búfer de subida */

static void liberar(conexion_t *c) {
    if (subida_de == c) subida_de = 0;       /* se cortó a medias: el búfer queda libre */
    c->estado = C_LIBRE;
    cambios = 1;
}

/* Cuántos datos de respuesta hay: los bytes van de iss+1 a iss+resp_len,
 * y el FIN ocupa un número de secuencia más (iss+1+resp_len). */
static uint32_t seq_fin(conexion_t *c) { return c->iss + 1 + (uint32_t)c->resp_len; }

/* Envía todo lo que la ventana del navegador permita, y al final el FIN */
static void enviar_pendiente(conexion_t *c) {
    uint32_t fin = seq_fin(c);
    while (seq_mayor(fin, c->snd_nxt)) {
        uint32_t en_vuelo = c->snd_nxt - c->snd_una;
        if (en_vuelo >= c->ventana_rem) return;            /* ventana llena: esperar ACK */
        uint32_t libre  = c->ventana_rem - en_vuelo;
        uint32_t quedan = fin - c->snd_nxt;
        uint32_t n = quedan;
        if (n > c->mss) n = c->mss;
        if (n > libre)  n = libre;
        int off = (int)(c->snd_nxt - (c->iss + 1));
        const uint8_t *trozo = (const uint8_t *)c->resp + off;
        if (c->arch_id >= 0) {
            /* Mejora 6: cabecera desde resp + cuerpo leído del archivo */
            static char seg[1400];
            int m = 0;
            while (m < (int)n && off + m < c->cab_len) { seg[m] = c->resp[off + m]; m++; }
            if (m < (int)n) {
                uint32_t desde = (uint32_t)(off + m - c->cab_len);
                m += (int)utf8_de_archivo(c->arch_id, c->arch_tam, desde, seg + m, (int)n - m);
            }
            trozo = (const uint8_t *)seg;
        }
        net_tcp_enviar(c->ip, SERVIDOR_WEB_PUERTO, c->puerto, c->snd_nxt, c->rcv_nxt,
                       TCP_ACK | TCP_PSH, MI_VENTANA, trozo, (uint16_t)n, 0);
        c->snd_nxt += n;
        c->t_envio = reloj_ticks();
    }
    if (!c->fin_enviado && c->snd_nxt == fin) {             /* todo enviado: FIN */
        net_tcp_enviar(c->ip, SERVIDOR_WEB_PUERTO, c->puerto, c->snd_nxt, c->rcv_nxt,
                       TCP_FIN | TCP_ACK, MI_VENTANA, 0, 0, 0);
        c->snd_nxt++;
        c->fin_enviado = 1;
        c->t_envio = reloj_ticks();
    }
}

static void enviar_ack(conexion_t *c) {
    net_tcp_enviar(c->ip, SERVIDOR_WEB_PUERTO, c->puerto, c->snd_nxt, c->rcv_nxt,
                   TCP_ACK, MI_VENTANA, 0, 0, 0);
}

static void enviar_synack(conexion_t *c) {
    net_tcp_enviar(c->ip, SERVIDOR_WEB_PUERTO, c->puerto, c->iss, c->rcv_nxt,
                   TCP_SYN | TCP_ACK, MI_VENTANA, 0, 0, 1);
    c->t_envio = reloj_ticks();
}

/* Respuesta a un paquete que no pertenece a ninguna conexión: RST ("aquí no hay nada") */
static void enviar_rst(uint32_t ip, uint16_t puerto, uint32_t seq, uint32_t ack, uint8_t flags_rec, int plen) {
    if (flags_rec & TCP_RST) return;
    if (flags_rec & TCP_ACK)
        net_tcp_enviar(ip, SERVIDOR_WEB_PUERTO, puerto, ack, 0, TCP_RST, 0, 0, 0, 0);
    else
        net_tcp_enviar(ip, SERVIDOR_WEB_PUERTO, puerto, 0,
                       seq + (uint32_t)plen + ((flags_rec & TCP_SYN) ? 1u : 0u) + ((flags_rec & TCP_FIN) ? 1u : 0u),
                       TCP_RST | TCP_ACK, 0, 0, 0, 0);
}

static conexion_t *buscar_conexion(uint32_t ip, uint16_t puerto) {
    for (int i = 0; i < MAX_CONEX; i++)
        if (conex[i].estado != C_LIBRE && conex[i].ip == ip && conex[i].puerto == puerto)
            return &conex[i];
    return 0;
}

/* Casilla libre; si no hay, se cierra la conexión abierta más vieja que no
 * ha pedido nada (los navegadores abren conexiones "por si acaso"). */
static conexion_t *casilla_nueva(void) {
    for (int i = 0; i < MAX_CONEX; i++)
        if (conex[i].estado == C_LIBRE) return &conex[i];
    conexion_t *vieja = 0;
    for (int i = 0; i < MAX_CONEX; i++) {
        if (conex[i].estado == C_ABIERTA && conex[i].pet_len == 0 &&
            (!vieja || seq_mayor(vieja->t_actividad, conex[i].t_actividad)))
            vieja = &conex[i];
    }
    if (vieja) {
        net_tcp_enviar(vieja->ip, SERVIDOR_WEB_PUERTO, vieja->puerto, vieja->snd_nxt, 0, TCP_RST, 0, 0, 0, 0);
        liberar(vieja);
    }
    return vieja;
}

static void armar_respuesta(conexion_t *c);   /* PARTE 2 */
static int  es_subida(conexion_t *c);         /* PARTE 5 */
static void subida_empezar(conexion_t *c);
static void subida_datos(conexion_t *c, const uint8_t *d, int n);
static void subida_terminar(conexion_t *c);

/* ¿Ya llegó la petición completa? (termina con una línea vacía) */
static int peticion_completa(conexion_t *c) {
    for (int i = 3; i < c->pet_len; i++)
        if (c->pet[i - 3] == '\r' && c->pet[i - 2] == '\n' && c->pet[i - 1] == '\r' && c->pet[i] == '\n')
            return 1;
    return c->pet_len >= PET_MAX - 1;   /* petición enorme: responder con lo que hay */
}

/* Lo llama net.c por cada segmento TCP que llega al puerto 80 */
void servidor_web_rx(uint32_t src_ip, const uint8_t *p, int len) {
    if (len < 20) return;
    uint16_t sport  = leer16(p);
    uint32_t seq    = leer32(p + 4);
    uint32_t ack    = leer32(p + 8);
    int      hlen   = ((p[12] >> 4) & 0xF) * 4;
    uint8_t  fl     = p[13];
    uint16_t vent   = leer16(p + 14);
    if (hlen < 20 || hlen > len) return;
    const uint8_t *datos = p + hlen;
    int plen = len - hlen;

    /* Servidor apagado: avisar al navegador que no hay nadie escuchando */
    if (!servidor_activo) { enviar_rst(src_ip, sport, seq, ack, fl, plen); return; }

    conexion_t *c = buscar_conexion(src_ip, sport);

    /* ---- 1) Saludo de tres pasos: llega SYN ---- */
    if (fl & TCP_SYN) {
        if (c && c->estado == C_SYN_RECIBIDO) { enviar_synack(c); return; }  /* SYN repetido */
        if (c) liberar(c);                    /* el puerto se reutilizó: conexión nueva */
        c = casilla_nueva();
        if (!c) return;                       /* tabla llena: el navegador lo reintentará */
        c->estado      = C_SYN_RECIBIDO;
        c->ip          = src_ip;
        c->puerto      = sport;
        c->iss         = 0x41520000u ^ (reloj_ticks() * 2654435761u);   /* "AR" + reloj */
        c->snd_una     = c->iss;
        c->snd_nxt     = c->iss + 1;
        c->rcv_nxt     = seq + 1;
        c->mss         = 536;                 /* valor por defecto de TCP */
        c->ventana_rem = vent ? vent : 1024;
        c->fin_enviado = c->fin_recibido = 0;
        c->reenvios    = 0;
        c->pet_len     = 0;
        c->resp_len    = 0;
        c->arch_id     = -1;
        c->t_actividad = reloj_ticks();
        /* Opciones del SYN: buscar la MSS (opción 2) */
        for (int i = 20; i + 1 < hlen; ) {
            uint8_t tipo = p[i];
            if (tipo == 0) break;
            if (tipo == 1) { i++; continue; }
            uint8_t ol = p[i + 1];
            if (ol < 2) break;
            if (tipo == 2 && ol == 4 && i + 3 < hlen) {
                uint16_t m = leer16(p + i + 2);
                if (m >= 256) c->mss = (m > 1400) ? 1400 : m;
            }
            i += ol;
        }
        enviar_synack(c);
        cambios = 1;
        return;
    }

    if (!c) { enviar_rst(src_ip, sport, seq, ack, fl, plen); return; }
    if (fl & TCP_RST) { liberar(c); return; }
    c->t_actividad = reloj_ticks();
    c->ventana_rem = vent;

    /* ---- 2) ACK del navegador ---- */
    if (fl & TCP_ACK) {
        if (c->estado == C_SYN_RECIBIDO) {
            if (ack != c->iss + 1) { enviar_rst(src_ip, sport, seq, ack, fl, plen); return; }
            c->estado  = C_ABIERTA;           /* ¡conexión establecida! */
            c->snd_una = ack;
            cambios = 1;
        } else if (seq_mayor(ack, c->snd_una) && seq_menor_igual(ack, c->snd_nxt)) {
            c->snd_una  = ack;                /* el navegador confirmó bytes */
            c->reenvios = 0;
            c->t_envio  = reloj_ticks();
        }
    }
    if (c->estado == C_SYN_RECIBIDO) return;

    /* ---- 3) Datos: la petición HTTP ---- */
    int mandar_ack = 0;
    if (plen > 0) {
        if (seq == c->rcv_nxt) {
            int acepta = plen;
            if (c->estado == C_SUBIENDO) {
                subida_datos(c, datos, plen);       /* Mejora 16: parte del archivo */
            } else if (c->estado == C_ABIERTA) {
                if (acepta > PET_MAX - 1 - c->pet_len) acepta = PET_MAX - 1 - c->pet_len;
                for (int i = 0; i < acepta; i++) c->pet[c->pet_len++] = (char)datos[i];
                c->pet[c->pet_len] = '\0';
            }
            /* Solo se confirma lo que se guardó: lo que no cupo lo reenvía TCP */
            c->rcv_nxt += (uint32_t)acepta;
        }
        mandar_ack = 1;   /* fuera de orden o repetido: ACK repetido pide reenvío */
    }

    /* ---- 4) FIN del navegador: ya no enviará más ---- */
    if ((fl & TCP_FIN) && seq + (uint32_t)plen == c->rcv_nxt && !c->fin_recibido) {
        c->rcv_nxt++;
        c->fin_recibido = 1;
        mandar_ack = 1;
    }

    if (c->estado == C_ABIERTA && (peticion_completa(c) || (c->fin_recibido && c->pet_len == 0))) {
        if (es_subida(c)) {
            subida_empezar(c);                    /* PARTE 5: queda en C_SUBIENDO */
        } else {
            if (c->pet_len > 0) armar_respuesta(c);   /* PARTE 2 */
            else c->resp_len = 0;                     /* cerró sin pedir nada: solo FIN */
            c->estado = C_RESPONDIENDO;
            mandar_ack = 0;                           /* los datos ya llevan el ACK */
        }
    }
    if (c->estado == C_SUBIENDO) {
        if (c->sub_llegaron >= c->sub_total) {    /* llegó completo: guardar y responder */
            subida_terminar(c);
            c->estado = C_RESPONDIENDO;
            mandar_ack = 0;
        } else if (c->fin_recibido) {             /* cerró a medias: no se guarda nada */
            enviar_ack(c);
            liberar(c);
            return;
        }
    }

    if (c->estado == C_RESPONDIENDO) {
        enviar_pendiente(c);
        /* ¿Terminó? FIN nuestro confirmado y FIN del navegador recibido */
        if (c->fin_enviado && c->snd_una == c->snd_nxt && c->fin_recibido) {
            if (mandar_ack) enviar_ack(c);
            liberar(c);
            return;
        }
    }
    if (mandar_ack) enviar_ack(c);
}

/* Reenvíos y limpieza; se llama en cada vuelta del bucle del servidor */
static void servidor_tick(void) {
    uint32_t ahora = reloj_ticks();
    for (int i = 0; i < MAX_CONEX; i++) {
        conexion_t *c = &conex[i];
        if (c->estado == C_LIBRE) continue;

        if (ahora - c->t_actividad > T_INACTIVA) {          /* 10 s sin noticias */
            net_tcp_enviar(c->ip, SERVIDOR_WEB_PUERTO, c->puerto, c->snd_nxt, 0, TCP_RST, 0, 0, 0, 0);
            liberar(c);
            continue;
        }
        if (c->estado == C_SYN_RECIBIDO && ahora - c->t_envio > T_REENVIO) {
            if (++c->reenvios > MAX_REENVIOS) { liberar(c); continue; }
            enviar_synack(c);
        } else if (c->estado == C_RESPONDIENDO) {
            if (c->fin_enviado && c->snd_una == c->snd_nxt) {
                /* Todo confirmado; si el navegador no manda su FIN en 2 s, cerrar igual */
                if (ahora - c->t_envio > 2 * T_REENVIO) liberar(c);
            } else if (ahora - c->t_envio > T_REENVIO) {
                /* Se perdió algo: volver a enviar desde el último byte confirmado */
                if (++c->reenvios > MAX_REENVIOS) { liberar(c); continue; }
                c->snd_nxt = c->snd_una;
                if (seq_menor_igual(c->snd_nxt, seq_fin(c))) c->fin_enviado = 0;
                if (c->ventana_rem == 0) c->ventana_rem = c->mss;   /* sondeo de ventana */
                enviar_pendiente(c);
            }
        }
    }
}

static int conexiones_abiertas(void) {
    int n = 0;
    for (int i = 0; i < MAX_CONEX; i++) if (conex[i].estado != C_LIBRE) n++;
    return n;
}

/* ======================================================================
 *  PARTE 2: HTTP (leer la petición y armar la respuesta)
 * ====================================================================== */

static char cuerpo[RESP_MAX];      /* cuerpo de la respuesta (página, archivo...) */
static int  cuerpo_len = 0;

static void c_add(const char *s) {
    while (*s && cuerpo_len < CUERPO_MAX) cuerpo[cuerpo_len++] = *s++;
}

/* Agrega un nombre del disco (código VGA) como texto HTML en UTF-8 */
static void c_add_nombre(const char *s) {
    for (; *s; s++) {
        if (*s == '<') c_add("&lt;");
        else if (*s == '>') c_add("&gt;");
        else if (*s == '&') c_add("&amp;");
        else if (*s == '"') c_add("&quot;");
        else cuerpo_len += vga_a_utf8(s, 1, cuerpo + cuerpo_len, CUERPO_MAX - cuerpo_len);
    }
}

/* Tipo de contenido según la extensión (el navegador lo necesita para saber
 * si es una página, una hoja de estilos o un programa JavaScript) */
static const char *tipo_mime(const char *nombre) {
    if (termina_en(nombre, ".html") || termina_en(nombre, ".htm")) return "text/html; charset=utf-8";
    if (termina_en(nombre, ".css"))  return "text/css; charset=utf-8";
    if (termina_en(nombre, ".js"))   return "text/javascript; charset=utf-8";
    if (termina_en(nombre, ".json")) return "application/json; charset=utf-8";
    if (termina_en(nombre, ".svg"))  return "image/svg+xml; charset=utf-8";
    return "text/plain; charset=utf-8";
}

/* Página sencilla para errores y avisos */
static void pagina_mensaje(const char *titulo, const char *detalle, const char *ruta) {
    cuerpo_len = 0;
    c_add("<!DOCTYPE html><html lang=\"es\"><head><meta charset=\"utf-8\"><title>");
    c_add(titulo);
    c_add("</title><style>body{font-family:sans-serif;background:#10243e;color:#eef;"
          "display:flex;justify-content:center;padding-top:10vh}div{background:#1b3a5f;"
          "padding:2em 3em;border-radius:12px}a{color:#7fd4ff}code{color:#ffd479}</style>"
          "</head><body><div><h1>");
    c_add(titulo);
    c_add("</h1><p>");
    c_add(detalle);
    if (ruta) { c_add(" <code>"); c_add_nombre(ruta); c_add("</code>"); }
    c_add("</p><p><a href=\"/\">Ver todos los archivos de ArgosOS</a></p>"
          "<p><small>Servidor web de ArgosOS (TIC340FS)</small></p></div></body></html>");
}

static const char *base_titulo(int16_t dir) {
    static char t[96];
    fs_ruta_de_nodo(dir, t, sizeof(t));
    return t;
}

/* Mejora 16: parte de la página que sube los archivos. La ejecuta el
 * navegador de Windows. Por cada archivo elegido hace la petición
 *     PUT /carpeta/nombre.txt      (y el contenido va en el cuerpo)
 * Si ya existe, ArgosOS contesta 409 y se pregunta antes de reemplazarlo. */
static const char pagina_subir[] =
"<div id=\"zona\"><p><b>Subir archivos a ArgosOS</b></p>"
"<input type=\"file\" id=\"elegir\" multiple hidden>"
"<button onclick=\"elegir.click()\">Subir archivo</button>"
"<p><small>También puedes arrastrarlos aquí. Solo texto (.txt, .html, .css, .js, .csv...) de hasta 32 KB.</small></p>"
"<ul id=\"avisos\"></ul></div>\n"
"<script>\n"
"const zona = document.getElementById('zona'), avisos = document.getElementById('avisos');\n"
"const elegir = document.getElementById('elegir');\n"
"const carpeta = document.body.dataset.carpeta;\n"
"function avisar(texto, bien) {\n"
"  const li = document.createElement('li');\n"
"  li.textContent = texto; li.className = bien ? 'bien' : 'mal';\n"
"  avisos.append(li);\n"
"}\n"
"// TIC340FS: sin espacios ni signos raros, 32 letras como máximo\n"
"function nombreParaArgos(n) {\n"
"  n = n.normalize('NFC').replace(/[^\\w.()\u00e1\u00e9\u00ed\u00f3\u00fa\u00c1\u00c9\u00cd\u00d3\u00da\u00fc\u00dc\u00f1\u00d1-]+/g, '_');\n"
"  const punto = n.lastIndexOf('.'), ext = punto > 0 ? n.slice(punto).slice(0, 10) : '';\n"
"  return n.length <= 32 ? n : n.slice(0, 32 - ext.length) + ext;\n"
"}\n"
"async function subir(archivo) {\n"
"  const nombre = nombreParaArgos(archivo.name);\n"
"  if (archivo.size > 65536) { avisar(nombre + ': pasa de 32 KB, no cabe', false); return; }\n"
"  const ruta = (carpeta + nombre).split('/').map(encodeURIComponent).join('/');\n"
"  try {\n"
"    let r = await fetch(ruta, { method: 'PUT', body: archivo });\n"
"    if (r.status === 409) {\n"
"      if (!confirm('Ya existe ' + nombre + ' en ArgosOS. \\u00bfReemplazarlo?')) { avisar(nombre + ': no se cambi\\u00f3', false); return; }\n"
"      r = await fetch(ruta + '?reemplazar=1', { method: 'PUT', body: archivo });\n"
"    }\n"
"    avisar(nombre + ': ' + await r.text(), r.ok);\n"
"  } catch (e) { avisar(nombre + ': no hubo respuesta de ArgosOS', false); }\n"
"}\n"
"async function subirTodos(lista) {\n"
"  avisos.innerHTML = '';\n"
"  for (const a of [...lista]) await subir(a);\n"
"  elegir.value = '';\n"
"  const p = new DOMParser().parseFromString(await (await fetch(location.href)).text(), 'text/html');\n"
"  document.getElementById('lista').innerHTML = p.getElementById('lista').innerHTML;\n"
"}\n"
"elegir.onchange = () => subirTodos(elegir.files);\n"
"document.ondragover = e => { e.preventDefault(); zona.className = 'encima'; };\n"
"document.ondragleave = () => zona.className = '';\n"
"document.ondrop = e => { e.preventDefault(); zona.className = ''; subirTodos(e.dataTransfer.files); };\n"
"</script>";

/* Lista de una carpeta. Se muestra en "/" (si no hay index.html) y siempre
 * en "/subir" + carpeta. Con 512 archivos (Mejora 14) puede no caber en una
 * respuesta: entonces se corta y se enlaza la página que sigue (?desde=N). */
static void pagina_carpeta(int16_t dir, int desde) {
    static fs_item_t items[MAX_NODOS];
    int n = fs_listar_hijos(dir, items, MAX_NODOS);
    char t[12];
    /* Enlaces con la ruta completa ("/sitio/index.html"), así funcionan
     * aunque la dirección se haya escrito sin "/" al final */
    static char base[96];
    fs_ruta_de_nodo(dir, base, sizeof(base) - 1);
    int lb = w_len(base);
    if (base[lb - 1] != '/') { base[lb++] = '/'; base[lb] = '\0'; }

    cuerpo_len = 0;
    c_add("<!DOCTYPE html><html lang=\"es\"><head><meta charset=\"utf-8\"><title>ArgosOS: ");
    c_add_nombre(base_titulo(dir));
    c_add("</title><style>body{font-family:sans-serif;background:#10243e;color:#eef;margin:2em}"
          "a{color:#7fd4ff;text-decoration:none}li{margin:.3em 0}small{color:#9ab}"
          "#zona{background:#1b3a5f;border:2px dashed #7fd4ff;border-radius:12px;padding:.5em 1.5em;max-width:46em}"
          "#zona.encima{background:#2a5a8f}button{background:#ffb347;color:#222;border:0;border-radius:8px;"
          "padding:.7em 1.6em;font-size:1em;cursor:pointer}.bien{color:#8fe388}.mal{color:#ffb0a0}</style>"
          "</head><body data-carpeta=\"");
    c_add_nombre(base);
    c_add("\"><h1>Archivos de ArgosOS en ");
    c_add_nombre(base_titulo(dir));
    c_add("</h1>");
    c_add(pagina_subir);
    c_add("<div id=\"lista\"><ul>");
    if (dir != -1) {
        static char arriba[96];
        fs_ruta_de_nodo(fs_padre_de_nodo(dir), arriba, sizeof(arriba));
        c_add("<li><a href=\"/subir");
        c_add_nombre(arriba);
        c_add("\">.. (volver a la carpeta anterior)</a></li>");
    }
    if (desde < 0 || desde >= n) desde = 0;
    int i = desde;
    for (; i < n && cuerpo_len < CUERPO_MAX - 900; i++) {
        c_add(items[i].tipo == NODO_DIR ? "<li><a href=\"/subir" : "<li><a href=\"");
        c_add_nombre(base);
        c_add_nombre(items[i].nombre);
        if (items[i].tipo == NODO_DIR) c_add("/");
        c_add("\">");
        c_add_nombre(items[i].nombre);
        if (items[i].tipo == NODO_DIR) c_add("/</a></li>");
        else { c_add("</a> <small>("); w_u32_str(items[i].tam, t); c_add(t); c_add(" bytes)</small></li>"); }
    }
    if (n == 0) c_add("<li>(carpeta vacía)</li>");
    c_add("</ul>");
    if (desde > 0 || i < n) {
        c_add("<p>Del "); w_u32_str((uint32_t)desde + 1u, t); c_add(t);
        c_add(" al "); w_u32_str((uint32_t)i, t); c_add(t);
        c_add(" de "); w_u32_str((uint32_t)n, t); c_add(t);
        if (desde > 0) c_add(" | <a href=\"?desde=0\">Ver los primeros</a>");
        if (i < n) {
            c_add(" | <a href=\"?desde="); w_u32_str((uint32_t)i, t); c_add(t);
            c_add("\">Ver los siguientes</a>");
        }
        c_add("</p>");
    }
    c_add("</div><p><small>Servidor web de ArgosOS: cada archivo puede tener hasta 32 KB.</small></p></body></html>");
}

static void anotar(const char *metodo, const char *ruta, int codigo, uint32_t bytes) {
    if (reg_num == REG_MAX) {
        for (int i = 1; i < REG_MAX; i++) registro[i - 1] = registro[i];
        reg_num--;
    }
    registro_t *r = &registro[reg_num++];
    uint8_t h = 0, m = 0, s = 0;
    reloj_obtener_hora_barra(&h, &m, &s);
    r->hora[0] = (char)('0' + h / 10); r->hora[1] = (char)('0' + h % 10); r->hora[2] = ':';
    r->hora[3] = (char)('0' + m / 10); r->hora[4] = (char)('0' + m % 10); r->hora[5] = ':';
    r->hora[6] = (char)('0' + s / 10); r->hora[7] = (char)('0' + s % 10); r->hora[8] = '\0';
    w_cpy(r->metodo, metodo, sizeof(r->metodo));
    w_cpy(r->ruta, ruta, sizeof(r->ruta));
    r->codigo = codigo;
    r->bytes  = bytes;
    total_peticiones++;
    total_bytes += bytes;
    cambios = 1;
}

/* Convierte "%C3%A1" -> bytes y quita "?consulta" y "#ancla" */
static void decodificar_ruta(const char *src, int n, char *out, int max) {
    int o = 0;
    for (int i = 0; i < n && o < max - 1; i++) {
        char ch = src[i];
        if (ch == '?' || ch == '#') break;
        if (ch == '%' && i + 2 < n) {
            int v = 0, ok = 1;
            for (int k = 1; k <= 2; k++) {
                char d = src[i + k];
                v <<= 4;
                if (d >= '0' && d <= '9') v |= d - '0';
                else if (d >= 'a' && d <= 'f') v |= d - 'a' + 10;
                else if (d >= 'A' && d <= 'F') v |= d - 'A' + 10;
                else ok = 0;
            }
            if (ok && v != 0) { out[o++] = (char)v; i += 2; continue; }
        }
        out[o++] = ch;
    }
    out[o] = '\0';
    utf8_a_vga_str(out);   /* "Canción.html" llega en UTF-8; el disco usa código VGA */
}

static const char *texto_estado(int codigo) {
    switch (codigo) {
        case 200: return "200 OK";
        case 201: return "201 Created";
        case 204: return "204 No Content";
        case 301: return "301 Moved Permanently";
        case 400: return "400 Bad Request";
        case 403: return "403 Forbidden";
        case 404: return "404 Not Found";
        case 405: return "405 Method Not Allowed";
        case 409: return "409 Conflict";
        case 411: return "411 Length Required";
        case 413: return "413 Content Too Large";
        case 415: return "415 Unsupported Media Type";
        case 503: return "503 Service Unavailable";
        case 507: return "507 Insufficient Storage";
        default:  return "500 Internal Server Error";
    }
}

/* Une cabecera + cuerpo en el búfer de la conexión */
static char ubicacion[272];   /* para 301: a dónde debe ir el navegador */

static void empaquetar(conexion_t *c, int codigo, const char *mime, const char *datos, int n, int solo_cabecera) {
    int r = 0;
    char num[12];
    const char *partes[] = {
        "HTTP/1.1 ", texto_estado(codigo),
        "\r\nServer: ArgosOS-Modulo11\r\nContent-Type: ", mime,
        "\r\nContent-Length: ", 0,
        "\r\nCache-Control: no-cache\r\n",
        codigo == 405 ? "Allow: GET, HEAD, PUT\r\n" : "",
        codigo == 301 ? "Location: " : "", codigo == 301 ? ubicacion : "", codigo == 301 ? "\r\n" : "",
        "Connection: close\r\n\r\n"
    };
    w_u32_str((uint32_t)n, num);
    partes[5] = num;
    for (int p = 0; p < (int)(sizeof(partes) / sizeof(partes[0])); p++)
        for (const char *s = partes[p]; *s && r < RESP_MAX; s++) c->resp[r++] = *s;
    c->arch_id = -1;
    c->cab_len = r;
    if (!solo_cabecera)
        for (int i = 0; i < n && r < RESP_MAX; i++) c->resp[r++] = datos[i];
    c->resp_len = r;
}

/* Mejora 16: "/subir" y "/subir/sitio/" muestran siempre la lista de la
 * carpeta con el botón, aunque tenga index.html. Devuelve la carpeta, o -2
 * si no es una de esas direcciones (o existe de verdad algo llamado "subir"). */
static int16_t ruta_de_subir(const char *ruta) {
    static const char pre[] = "/subir";
    int k = 0;
    while (pre[k] && ruta[k] == pre[k]) k++;
    if (pre[k] || (ruta[k] != '\0' && ruta[k] != '/')) return -2;
    int16_t id; uint8_t tipo;
    if (fs_buscar_ruta(pre, &id, &tipo) == 0) return -2;
    if (fs_buscar_ruta(ruta + k, &id, &tipo) != 0 || tipo != NODO_DIR) return -2;
    return id;
}

/* Valor de "?nombre=123" en la dirección pedida (0 si no está) */
static int numero_en_consulta(const char *url, int n, const char *nombre) {
    int ln = w_len(nombre), i = 0;
    while (i < n && url[i] != '?') i++;
    for (; i + ln + 1 < n; i++) {
        if (url[i] != '?' && url[i] != '&') continue;
        int k = 0;
        while (k < ln && url[i + 1 + k] == nombre[k]) k++;
        if (k < ln || url[i + 1 + ln] != '=') continue;
        int v = 0;
        for (int j = i + ln + 2; j < n && url[j] >= '0' && url[j] <= '9' && v < 100000; j++) v = v * 10 + (url[j] - '0');
        return v;
    }
    return 0;
}

static void armar_respuesta(conexion_t *c) {
    /* Primera línea: "GET /Prueba.html HTTP/1.1" */
    char metodo[8];
    int i = 0, m = 0;
    while (i < c->pet_len && c->pet[i] != ' ' && m < 7) metodo[m++] = c->pet[i++];
    metodo[m] = '\0';
    while (i < c->pet_len && c->pet[i] == ' ') i++;
    int ini = i;
    while (i < c->pet_len && c->pet[i] != ' ' && c->pet[i] != '\r' && c->pet[i] != '\n') i++;

    static char ruta[256];
    decodificar_ruta(c->pet + ini, i - ini, ruta, sizeof(ruta));
    if (!ruta[0]) { ruta[0] = '/'; ruta[1] = '\0'; }

    int head = w_igual(metodo, "HEAD");
    if (!w_igual(metodo, "GET") && !head) {
        pagina_mensaje("405: método no permitido", "El servidor de ArgosOS solo entiende GET, HEAD y PUT.", 0);
        empaquetar(c, 405, "text/html; charset=utf-8", cuerpo, cuerpo_len, 0);
        anotar(metodo, ruta, 405, (uint32_t)cuerpo_len);
        return;
    }

    /* El navegador pide el ícono de la pestaña por su cuenta: respuesta vacía y sin anotar */
    if (w_igual(ruta, "/favicon.ico")) { empaquetar(c, 204, "text/plain", "", 0, 1); return; }

    int16_t id; uint8_t tipo;
    int codigo = 200;
    const char *mime = "text/html; charset=utf-8";
    int desde = numero_en_consulta(c->pet + ini, i - ini, "desde");
    int16_t dir_subir = ruta_de_subir(ruta);                  /* Mejora 16 */
    if (dir_subir != -2) {
        pagina_carpeta(dir_subir, desde);
    } else if (fs_buscar_ruta(ruta, &id, &tipo) != 0) {
        codigo = 404;
        pagina_mensaje("404: no encontrado", "En el disco de ArgosOS no existe", ruta);
    } else {
        int lr = w_len(ruta);
        if (tipo == NODO_DIR && ruta[lr - 1] != '/') {
            /* "/sitio" -> "/sitio/": así los enlaces relativos de su
             * index.html (estilos.css, script.js) se buscan dentro de la carpeta */
            w_cpy(ubicacion, c->pet + ini, (i - ini) + 1 < 250 ? (i - ini) + 1 : 250);
            int lu = w_len(ubicacion);
            for (int q = 0; q < lu; q++) if (ubicacion[q] == '?' || ubicacion[q] == '#') { lu = q; break; }
            ubicacion[lu++] = '/'; ubicacion[lu] = '\0';
            pagina_mensaje("301: carpeta", "La carpeta está en", ubicacion);
            empaquetar(c, 301, "text/html; charset=utf-8", cuerpo, cuerpo_len, head);
            anotar(metodo, ruta, 301, head ? 0u : (uint32_t)cuerpo_len);
            return;
        }
        if (tipo == NODO_DIR) {
            int16_t idx; uint8_t t2;
            static char ruta_index[272];
            w_cpy(ruta_index, ruta, 250);
            int l = w_len(ruta_index);
            if (l == 0 || ruta_index[l - 1] != '/') { ruta_index[l++] = '/'; ruta_index[l] = '\0'; }
            w_cpy(ruta_index + l, "index.html", sizeof(ruta_index) - l);
            if (fs_buscar_ruta(ruta_index, &idx, &t2) == 0 && t2 == NODO_ARCH) {
                id = idx; tipo = NODO_ARCH;       /* la carpeta tiene index.html */
            } else {
                pagina_carpeta(id, desde);
            }
        }
        if (tipo == NODO_ARCH) {
            uint32_t tam = 0; uint16_t perm = 0;
            if (fs_info_nodo(id, &tam, &perm) != 0) {
                codigo = 404;
                pagina_mensaje("404: no encontrado", "En el disco de ArgosOS no existe", ruta);
            } else if (!(perm & PERM_R)) {
                codigo = 403;
                pagina_mensaje("403: sin permiso de lectura",
                               "El archivo existe pero no tiene permiso r (usa chmod):", ruta);
            } else {
                static char nombre[MAX_NOMBRE];
                char *ult = ruta;
                for (char *q = ruta; *q; q++) if (*q == '/') ult = q + 1;
                w_cpy(nombre, ult, sizeof(nombre));
                if (!nombre[0]) w_cpy(nombre, "index.html", sizeof(nombre));
                mime = tipo_mime(nombre);
                /* Mejoras 7 + 8: una tabla de /bd se muestra como tabla HTML */
                if (termina_en(nombre, ".tabla") && fs_padre_de_nodo(id) == fs_dir_raiz("bd", 0, 0)) {
                    static char html[RESP_MAX];
                    int nh = bd_a_html(nombre, html, RESP_MAX - 600);
                    if (nh > 0) {
                        cuerpo_len = vga_a_utf8(html, nh, cuerpo, RESP_MAX - 512);
                        mime = "text/html; charset=utf-8";
                        empaquetar(c, 200, mime, cuerpo, cuerpo_len, head);
                        anotar(metodo, ruta, 200, head ? 0u : (uint32_t)cuerpo_len);
                        return;
                    }
                }
                /* Mejora 6: solo la cabecera va al búfer; el archivo se
                 * envía leyéndolo de TIC340FS por partes. */
                uint32_t largo = utf8_de_archivo(id, tam, 0, 0, 0);
                empaquetar(c, 200, mime, "", (int)largo, 1);
                if (!head) {
                    c->arch_id  = id;
                    c->arch_tam = tam;
                    c->resp_len = c->cab_len + (int)largo;
                }
                anotar(metodo, ruta, 200, head ? 0u : largo);
                return;
            }
        }
    }
    empaquetar(c, codigo, mime, cuerpo, cuerpo_len, head);
    anotar(metodo, ruta, codigo, head ? 0u : (uint32_t)cuerpo_len);
}

/* ======================================================================
 *  PARTE 5 (Mejora 16): recibir archivos desde Windows
 *
 *  Navegador                                   ArgosOS
 *  PUT /Colegio/nota.txt  +  1200 bytes  --->  C_ABIERTA: lee la cabecera
 *     (en varios segmentos TCP de ~1400 B)     C_SUBIENDO: junta los bytes
 *                                              en 'sub_buf' (E/S, Clase 11)
 *                                              ¿llegaron los 1200? -> pasa el
 *                                              texto a código VGA y lo guarda
 *  <---  201 Created  "Guardado..."            en TIC340FS y en el disco
 *
 *  El archivo solo se escribe cuando llegó COMPLETO: si la conexión se corta
 *  a la mitad, en el disco no queda un archivo a medias.
 * ====================================================================== */
static uint8_t sub_buf[SUBIDA_MAX];          /* lo que manda el navegador (UTF-8) */
static char    sub_texto[MAX_ARCHIVO];       /* lo mismo en código VGA, listo para guardar */

static int es_subida(conexion_t *c) {
    return c->pet_len > 4 && c->pet[0] == 'P' && c->pet[1] == 'U' && c->pet[2] == 'T' && c->pet[3] == ' ';
}

/* Busca "Content-Length: 1200" en la cabecera. Devuelve -1 si no está. */
static int32_t largo_del_cuerpo(const char *p, int n) {
    static const char campo[] = "\ncontent-length:";
    for (int i = 0; i + 16 < n; i++) {
        int k = 0;
        while (campo[k] && w_min(p[i + k]) == campo[k]) k++;
        if (campo[k]) continue;
        i += k;
        while (i < n && p[i] == ' ') i++;
        if (i >= n || p[i] < '0' || p[i] > '9') return -1;
        int32_t v = 0;
        for (; i < n && p[i] >= '0' && p[i] <= '9'; i++) if (v <= SUBIDA_TOPE) v = v * 10 + (p[i] - '0');
        return v;
    }
    return -1;
}

static void subida_responder(conexion_t *c, int codigo, const char *texto) {
    static char ruta[256];
    int ini = 4, fin = 4;
    while (fin < c->pet_len && c->pet[fin] != ' ' && c->pet[fin] != '\r') fin++;
    decodificar_ruta(c->pet + ini, fin - ini, ruta, sizeof(ruta));
    empaquetar(c, codigo, "text/plain; charset=utf-8", texto, w_len(texto), 0);
    anotar("PUT", ruta, codigo, (uint32_t)w_len(texto));
    if (subida_de == c) subida_de = 0;
}

/* Llegó la cabecera del PUT. Sus primeros datos pueden venir pegados. */
static void subida_empezar(conexion_t *c) {
    int h = 4;
    while (h < c->pet_len && !(c->pet[h - 4] == '\r' && c->pet[h - 3] == '\n' &&
                               c->pet[h - 2] == '\r' && c->pet[h - 1] == '\n')) h++;
    int32_t largo = largo_del_cuerpo(c->pet, h);
    c->sub_total = c->sub_llegaron = 0;
    c->estado = C_SUBIENDO;
    /* Con sub_total = 0 se pasa directo a responder, sin esperar el cuerpo */
    if (largo < 0 || largo > SUBIDA_TOPE) return;
    c->sub_total = (uint32_t)largo;
    if (!subida_de) subida_de = c;           /* si otra subida usa el búfer, esta recibirá un 503 */
    subida_datos(c, (const uint8_t *)c->pet + h, c->pet_len - h);
}

static void subida_datos(conexion_t *c, const uint8_t *d, int n) {
    for (int i = 0; i < n && c->sub_llegaron < c->sub_total; i++) {
        if (subida_de == c && c->sub_llegaron < SUBIDA_MAX) sub_buf[c->sub_llegaron] = d[i];
        c->sub_llegaron++;                   /* lo que no cabe se cuenta y se descarta */
    }
}

/* ---------- Texto de Windows -> código VGA de ArgosOS ---------- */

/* Lee un símbolo UTF-8 de p. Devuelve cuántos bytes ocupa, o 0 si no es válido. */
static int leer_utf8(const uint8_t *p, int n, uint32_t *cp) {
    int k = (p[0] >= 0xF0 && p[0] < 0xF5) ? 4 : (p[0] >= 0xE0 && p[0] < 0xF0) ? 3 : (p[0] >= 0xC2 && p[0] < 0xE0) ? 2 : 0;
    if (k == 0 || k > n) return 0;
    *cp = p[0] & (0xFF >> (k + 1));
    for (int i = 1; i < k; i++) {
        if ((p[i] & 0xC0) != 0x80) return 0;
        *cp = (*cp << 6) | (p[i] & 0x3F);
    }
    return k;
}

static int es_utf8(const uint8_t *p, int n) {
    uint32_t cp;
    for (int i = 0; i < n; ) {
        int k = p[i] < 0x80 ? 1 : leer_utf8(p + i, n - i, &cp);
        if (k == 0) return 0;
        i += k;
    }
    return 1;
}

/* Los símbolos que ArgosOS no tiene (emojis, comillas “ ”...) se escriben
 * con el código de cada lenguaje, así la página se ve igual en Windows:
 *   HTML: &#128512;     JavaScript: \uD83D\uDE00     CSS: \1F600         */
enum { T_TEXTO, T_HTML, T_JS, T_CSS };

static int poner_hex(char *out, uint32_t v, int digitos) {
    for (int i = 0; i < digitos; i++) out[i] = "0123456789ABCDEF"[(v >> ((digitos - 1 - i) * 4)) & 0xF];
    return digitos;
}

static int escapar(uint32_t cp, int tipo, char *out) {
    int o = 0;
    if (tipo == T_HTML) {
        out[o++] = '&'; out[o++] = '#';
        w_u32_str(cp, out + o);
        o += w_len(out + o);
        out[o++] = ';';
    } else if (tipo == T_CSS) {
        out[o++] = '\\'; o += poner_hex(out + o, cp, 6);     /* con 6 dígitos no hace falta separador */
    } else if (cp > 0xFFFF) {                               /* JS: par sustituto */
        cp -= 0x10000;
        out[o++] = '\\'; out[o++] = 'u'; o += poner_hex(out + o, 0xD800 + (cp >> 10), 4);
        out[o++] = '\\'; out[o++] = 'u'; o += poner_hex(out + o, 0xDC00 + (cp & 0x3FF), 4);
    } else {
        out[o++] = '\\'; out[o++] = 'u'; o += poner_hex(out + o, cp, 4);
    }
    return o;
}

/* ¿En p empieza la etiqueta 'et'? ("<script", "</style"...) */
static int etiqueta(const uint8_t *p, int n, const char *et) {
    int k = 0;
    while (et[k] && k < n && w_min((char)p[k]) == et[k]) k++;
    return et[k] == '\0';
}

/* Pasa 'n' bytes de sub_buf a sub_texto. Devuelve el largo, -1 si no es
 * texto (una imagen, un .docx...) o -2 si no cabe en 32 KB. */
static int subida_a_vga(int n, int tipo, int *perdidos) {
    const uint8_t *p = sub_buf;
    int utf8 = es_utf8(p, n), i = 0, o = 0, dentro = tipo;
    if (n >= 3 && p[0] == 0xEF && p[1] == 0xBB && p[2] == 0xBF) i = 3;     /* marca BOM del Bloc de notas */
    *perdidos = 0;
    while (i < n) {
        char sal[16];
        int k = 0, usa = 1;
        uint32_t cp = p[i];
        if (cp >= 0x80) {
            /* Si no es UTF-8 es ANSI (Windows-1252): 1 byte = 1 símbolo */
            if (utf8) usa = leer_utf8(p + i, n - i, &cp);
            else if (cp == 0x93 || cp == 0x94) cp = '"';
            else if (cp == 0x91 || cp == 0x92) cp = '\'';
            else if (cp == 0x96 || cp == 0x97) cp = '-';
            else if (cp < 0xA0) cp = 0xFFFD;
        }
        if (tipo == T_HTML && cp == '<') {            /* un .html lleva CSS y JS dentro */
            if (etiqueta(p + i, n - i, "<script")) dentro = T_JS;
            else if (etiqueta(p + i, n - i, "<style")) dentro = T_CSS;
            else if (etiqueta(p + i, n - i, "</script") || etiqueta(p + i, n - i, "</style")) dentro = T_HTML;
        }
        if (cp == '\t') { sal[k++] = ' '; sal[k++] = ' '; }              /* como la tecla Tab del editor */
        else if (cp == '\r') { if (i + 1 >= n || p[i + 1] != '\n') sal[k++] = '\n'; }   /* Windows usa \r\n */
        else if (cp == '\n' || (cp >= 32 && cp < 127)) sal[k++] = (char)cp;
        else if (cp < 128) return -1;                                   /* byte de control: no es texto */
        else {
            int t = TABLA_N;
            if (cp >= 0xC0 && cp <= 0xFF) { for (t = 0; t < TABLA_N && !(tabla_u8a[t] == 0xC3 && tabla_u8b[t] == cp - 0x40); t++) { } }
            else if (cp >= 0xA0 && cp < 0xC0) { for (t = 0; t < TABLA_N && !(tabla_u8a[t] == 0xC2 && tabla_u8b[t] == cp); t++) { } }
            if (t < TABLA_N) sal[k++] = (char)tabla_vga[t];
            else if (cp == 0xFEFF || cp == 0xFE0F || cp == 0x200B) { }  /* invisibles */
            else if (dentro != T_TEXTO) k = escapar(cp, dentro, sal);
            else if (cp == 0xA0) sal[k++] = ' ';
            else if (cp == 0x2018 || cp == 0x2019) sal[k++] = '\'';
            else if (cp == 0x201C || cp == 0x201D || cp == 0xAB || cp == 0xBB) sal[k++] = '"';
            else if (cp >= 0x2010 && cp <= 0x2015) sal[k++] = '-';
            else if (cp == 0x2022) sal[k++] = '*';
            else if (cp == 0x2026) { sal[k++] = '.'; sal[k++] = '.'; sal[k++] = '.'; }
            else { sal[k++] = '?'; (*perdidos)++; }
        }
        if (o + k > MAX_ARCHIVO - 1) return -2;
        for (int j = 0; j < k; j++) sub_texto[o++] = sal[j];
        i += usa;
    }
    sub_texto[o] = '\0';
    return o;
}

/* Ya llegó todo el archivo: revisarlo, convertirlo, guardarlo y contestar */
static void subida_terminar(conexion_t *c) {
    static char ruta[256], msg[160];
    int fin = 4;
    while (fin < c->pet_len && c->pet[fin] != ' ' && c->pet[fin] != '\r') fin++;
    int reemplazar = numero_en_consulta(c->pet + 4, fin - 4, "reemplazar");
    decodificar_ruta(c->pet + 4, fin - 4, ruta, sizeof(ruta));

    if (subida_de != c) {
        int32_t largo = largo_del_cuerpo(c->pet, c->pet_len);
        if (largo < 0) subida_responder(c, 411, "Falta el tamaño del archivo");
        else if (largo > SUBIDA_TOPE) subida_responder(c, 413, "El archivo pasa de 32 KB");
        else subida_responder(c, 503, "ArgosOS está recibiendo otro archivo, intenta de nuevo");
        return;
    }
    /* 1) ¿Quien está usando ArgosOS puede escribir? (mismos permisos que en la consola) */
    if (!kernel_sesion_abierta()) { subida_responder(c, 403, "Primero inicia sesión en ArgosOS"); return; }
    if (fs_get_rol() == ROL_INVITADO) {
        audit_registrar(LOG_ALERT, kernel_usuario_corto(), "DENEGADO", "Invitado: subida desde el navegador");
        subida_responder(c, 403, "En ArgosOS está abierto el Modo Invitado (solo lectura)");
        return;
    }
    /* 2) ¿Dónde va? Separar "/Colegio/" y "nota.txt" */
    char *nombre = ruta;
    for (char *q = ruta; *q; q++) if (*q == '/') nombre = q + 1;
    static char carpeta[256];
    w_cpy(carpeta, ruta, (int)(nombre - ruta) + 1);
    int nombre_mal = (!nombre[0] || w_len(nombre) >= MAX_NOMBRE);
    for (char *q = nombre; *q; q++) if (*q == ' ' || (uint8_t)*q < 32) nombre_mal = 1;
    if (nombre_mal) { subida_responder(c, 400, "Nombre no válido (de 1 a 32 letras, sin espacios)"); return; }
    int16_t dir, id; uint8_t tipo;
    if (fs_buscar_ruta(carpeta, &dir, &tipo) != 0 || tipo != NODO_DIR) {
        subida_responder(c, 404, "Esa carpeta ya no existe en ArgosOS");
        return;
    }
    if (fs_es_papelera_o_dentro(dir)) { subida_responder(c, 403, "No se puede subir a la Papelera"); return; }
    if (dir == -1 && w_igual(nombre, "usuarios.txt")) {
        subida_responder(c, 403, "Es un archivo del sistema (las cuentas), no se reemplaza");
        return;
    }
    int existe = (fs_buscar_ruta(ruta, &id, &tipo) == 0);
    if (existe && tipo == NODO_DIR) { subida_responder(c, 403, "Ya hay una carpeta con ese nombre"); return; }
    if (existe && !reemplazar) { subida_responder(c, 409, "Ya existe un archivo con ese nombre"); return; }

    /* 3) Convertir el texto */
    if (c->sub_total > SUBIDA_MAX) { subida_responder(c, 413, "El archivo pasa de 32 KB"); return; }
    int tt = (termina_en(nombre, ".html") || termina_en(nombre, ".htm") || termina_en(nombre, ".svg")) ? T_HTML :
             (termina_en(nombre, ".js") || termina_en(nombre, ".json")) ? T_JS :
             termina_en(nombre, ".css") ? T_CSS : T_TEXTO;
    int perdidos = 0;
    int n = subida_a_vga((int)c->sub_total, tt, &perdidos);
    if (n == -1) { subida_responder(c, 415, "No es un archivo de texto (ArgosOS no guarda imágenes, Word ni PDF)"); return; }
    if (n == -2) { subida_responder(c, 413, "El archivo pasa de 32 KB"); return; }

    /* 4) Guardar en TIC340FS y enseguida en el disco */
    const char *err = 0;
    if (fs_guardar_en_dir(dir, nombre, sub_texto, &err) != 0) {
        subida_responder(c, 507, err ? err : "No se pudo guardar");
        return;
    }
    audit_registrar(LOG_OK, kernel_usuario_corto(), "SUBIDA", nombre);
    int en_disco = (fs_save_silencioso(&err) == 0);
    w_cpy(msg, en_disco ? "guardado en ArgosOS" : "guardado solo en la memoria de ArgosOS (sin disco)", sizeof(msg));
    if (perdidos) {
        int l = w_len(msg);
        w_cpy(msg + l, " (", (int)sizeof(msg) - l);
        w_u32_str((uint32_t)perdidos, msg + w_len(msg));
        l = w_len(msg);
        w_cpy(msg + l, perdidos == 1 ? " símbolo que ArgosOS no tiene quedó como ?)"
                                     : " símbolos que ArgosOS no tiene quedaron como ?)", (int)sizeof(msg) - l);
    }
    subida_responder(c, existe ? 200 : 201, msg);

    /* 5) Avisar arriba en la pantalla, esté donde esté el usuario */
    recordatorio_avisar_de("RECIBIDO DE WINDOWS", nombre);
}

/* ======================================================================
 *  PARTE 3: página de ejemplo (Prueba.html + estilos.css + script.js)
 * ====================================================================== */

static const char ejemplo_html[] =
"<!DOCTYPE html>\n"
"<html lang=\"es\">\n"
"<head>\n"
"  <meta charset=\"utf-8\">\n"
"  <meta name=\"viewport\" content=\"width=device-width, initial-scale=1\">\n"
"  <title>Prueba desde ArgosOS</title>\n"
"  <link rel=\"stylesheet\" href=\"estilos.css\">\n"
"</head>\n"
"<body>\n"
"  <header>\n"
"    <h1>¡Hola desde ArgosOS!</h1>\n"
"    <p>Esta página está guardada en el disco de ArgosOS (TIC340FS)\n"
"    y la entrega su servidor web por el puerto 80.</p>\n"
"  </header>\n"
"  <main>\n"
"    <section class=\"tarjeta\">\n"
"      <h2>Contador</h2>\n"
"      <p id=\"numero\" class=\"grande\">0</p>\n"
"      <button id=\"boton\">Sumar 1</button>\n"
"    </section>\n"
"    <section class=\"tarjeta\">\n"
"      <h2>Hora de tu PC</h2>\n"
"      <p id=\"hora\" class=\"grande\">--:--:--</p>\n"
"      <button id=\"color\">Cambiar color</button>\n"
"    </section>\n"
"  </main>\n"
"  <footer>Archivos: Prueba.html, estilos.css y script.js\n"
"  (cada uno de máximo 32 KB en TIC340FS)</footer>\n"
"  <script src=\"script.js\"></script>\n"
"</body>\n"
"</html>\n";

static const char ejemplo_css[] =
"/* Estilos de Prueba.html (guardado en ArgosOS) */\n"
"body {\n"
"  margin: 0;\n"
"  font-family: Segoe UI, Arial, sans-serif;\n"
"  background: linear-gradient(135deg, #0b1d33, #1f4e79);\n"
"  color: #f2f6ff;\n"
"  min-height: 100vh;\n"
"}\n"
"header { text-align: center; padding: 2em 1em 1em; }\n"
"h1 { font-size: 2.6em; margin: 0 0 .3em; color: #7fd4ff; }\n"
"main {\n"
"  display: flex;\n"
"  gap: 1.5em;\n"
"  justify-content: center;\n"
"  flex-wrap: wrap;\n"
"  padding: 1em;\n"
"}\n"
".tarjeta {\n"
"  background: rgba(255, 255, 255, .1);\n"
"  border-radius: 14px;\n"
"  padding: 1.2em 2em;\n"
"  min-width: 220px;\n"
"  text-align: center;\n"
"  box-shadow: 0 6px 18px rgba(0, 0, 0, .35);\n"
"  transition: background .4s;\n"
"}\n"
".grande { font-size: 2.4em; font-weight: bold; margin: .3em 0; }\n"
"button {\n"
"  background: #ffb347;\n"
"  color: #222;\n"
"  border: 0;\n"
"  border-radius: 8px;\n"
"  padding: .6em 1.4em;\n"
"  font-size: 1em;\n"
"  cursor: pointer;\n"
"}\n"
"button:hover { background: #ffd27f; }\n"
"footer { text-align: center; padding: 2em; color: #9fb7d1; }\n";

static const char ejemplo_js[] =
"// Programa de Prueba.html (guardado en ArgosOS)\n"
"// Lo ejecuta el navegador de Windows, no ArgosOS.\n"
"let cuenta = 0;\n"
"const numero = document.getElementById('numero');\n"
"document.getElementById('boton').addEventListener('click', function () {\n"
"  cuenta = cuenta + 1;\n"
"  numero.textContent = cuenta;\n"
"});\n"
"\n"
"function mostrarHora() {\n"
"  const ahora = new Date();\n"
"  document.getElementById('hora').textContent = ahora.toLocaleTimeString();\n"
"}\n"
"mostrarHora();\n"
"setInterval(mostrarHora, 1000);\n"
"\n"
"const colores = ['rgba(255,255,255,.1)', 'rgba(127,212,255,.3)',\n"
"                 'rgba(255,179,71,.3)', 'rgba(140,255,160,.3)'];\n"
"let c = 0;\n"
"document.getElementById('color').addEventListener('click', function () {\n"
"  c = (c + 1) % colores.length;\n"
"  document.querySelectorAll('.tarjeta').forEach(function (t) {\n"
"    t.style.background = colores[c];\n"
"  });\n"
"});\n"
"console.log('Prueba.html cargada desde el servidor web de ArgosOS');\n";

/* Crea los 3 archivos en la raíz. No pisa archivos que ya existan.
 * Devuelve cuántos creó, o -1 si hubo un error (texto en *err). */
static int crear_ejemplo(const char **err) {
    static const char *nombres[3] = { "Prueba.html", "estilos.css", "script.js" };
    static const char *textos[3]  = { ejemplo_html, ejemplo_css, ejemplo_js };
    static char buf[MAX_DATOS];
    int creados = 0;
    for (int k = 0; k < 3; k++) {
        char ruta[40] = "/";
        w_cpy(ruta + 1, nombres[k], sizeof(ruta) - 1);
        int16_t id; uint8_t t;
        if (fs_buscar_ruta(ruta, &id, &t) == 0) continue;     /* ya existe: no se toca */
        w_cpy(buf, textos[k], sizeof(buf));
        utf8_a_vga_str(buf);           /* tildes como las guarda el teclado de ArgosOS */
        if (fs_guardar_raiz_archivo(nombres[k], buf, err) != 0) return -1;
        creados++;
    }
    return creados;
}

/* ======================================================================
 *  PARTE 4: pantalla del servidor
 * ====================================================================== */

/* Dirección principal que se muestra: /Prueba.html si existe, si no el
 * primer .html del disco, y si no hay ninguno la lista de archivos "/" */
static void url_principal(char *out, int max) {
    int16_t id; uint8_t t;
    if (fs_buscar_ruta("/Prueba.html", &id, &t) == 0) { w_cpy(out, "/Prueba.html", max); return; }
    int16_t ids[1];
    if (fs_archivos_con_extension(".html", ids, 1) == 1) { fs_ruta_de_nodo(ids[0], out, max); return; }
    w_cpy(out, "/", max);
}

static void linea_url(char *out, int max, const char *ruta) {
    char pc[8];
    w_u32_str(SERVIDOR_WEB_PUERTO_PC, pc);
    w_cpy(out, "http://localhost:", max);
    int l = w_len(out);
    w_cpy(out + l, pc, max - l);
    l = w_len(out);
    w_cpy(out + l, ruta, max - l);
}

static void barra_abajo(const char *texto, int aviso) {
    char vacio[81];
    for (int i = 0; i < 80; i++) vacio[i] = ' ';
    vacio[80] = '\0';
    uint8_t col = kcol_barra();
    kvga_texto_en(0, 24, col, vacio);
    kvga_texto_en(1, 24, aviso ? (uint8_t)((col & 0xF0) | 0x0E) : col, texto);
}

static void dibujar(const char *aviso) {
    char linea[96], num[12];
    kvga_barra_titulo("ARGOS - SERVIDOR WEB (Módulo 11)");
    kvga_limpiar_area(1, 23, kcol_fondo());
    kvga_dibujar_caja(1, 1, 78, 9, kcol_caja(), kcol_borde());
    kvga_texto_en(3, 2, kcol_caja_tit(), "Servidor encendido. En Windows abre tu navegador y escribe:");

    char principal[80];
    url_principal(principal, sizeof(principal));
    linea_url(linea, sizeof(linea), principal);
    kvga_texto_en(6, 4, kcol_caja_tit(), linea);

    /* Otras páginas .html del disco */
    int16_t ids[3];
    int n = fs_archivos_con_extension(".html", ids, 3);
    kvga_texto_en(3, 6, kcol_caja_ten(), "Páginas:");
    int x = 12;
    if (n == 0) kvga_texto_en(x, 6, kcol_caja_ten(), "ninguna todavía (pulsa N para crear Prueba.html)");
    for (int i = 0; i < n; i++) {
        char r[64];
        fs_ruta_de_nodo(ids[i], r, sizeof(r));
        if (x + w_len(r) > 74) { kvga_texto_en(x, 6, kcol_caja_ten(), "..."); break; }
        kvga_texto_en(x, 6, kcol_caja(), r);
        x += w_len(r) + 3;
    }
    kvga_texto_en(3, 7, kcol_caja_ten(), "Ver la lista y SUBIR archivos: ");
    linea_url(linea, sizeof(linea), "/subir");
    kvga_texto_en(34, 7, kcol_caja(), linea);

    /* Datos técnicos */
    w_cpy(linea, "IP de ArgosOS: ", sizeof(linea));
    uint32_t ip = net_mi_ip();
    int l = w_len(linea);
    for (int k = 3; k >= 0; k--) {
        w_u32_str((ip >> (k * 8)) & 0xFF, num);
        w_cpy(linea + l, num, sizeof(linea) - l); l = w_len(linea);
        if (k) { linea[l++] = '.'; linea[l] = '\0'; }
    }
    w_cpy(linea + l, "  puerto 80  |  VirtualBox: 47880 de Windows -> 80", sizeof(linea) - l);
    kvga_texto_en(3, 8, kcol_caja_ten(), linea);

    /* Contadores */
    w_cpy(linea, "Peticiones: ", sizeof(linea));
    w_u32_str(total_peticiones, num); l = w_len(linea); w_cpy(linea + l, num, sizeof(linea) - l);
    l = w_len(linea); w_cpy(linea + l, "   Bytes enviados: ", sizeof(linea) - l);
    w_u32_str(total_bytes, num); l = w_len(linea); w_cpy(linea + l, num, sizeof(linea) - l);
    l = w_len(linea); w_cpy(linea + l, "   Conexiones TCP abiertas: ", sizeof(linea) - l);
    w_u32_str((uint32_t)conexiones_abiertas(), num); l = w_len(linea); w_cpy(linea + l, num, sizeof(linea) - l);
    kvga_texto_en(2, 11, kcol_acento(), linea);

    /* Registro de peticiones */
    kvga_texto_en(2, 13, kcol_tenue(), "HORA      MÉTODO  RUTA                                       CÓDIGO  BYTES");
    if (reg_num == 0)
        kvga_texto_en(2, 14, kcol_tenue(), "(todavía no llega ninguna petición)");
    for (int i = 0; i < reg_num; i++) {
        registro_t *r = &registro[i];
        int y = 14 + i;
        kvga_texto_en(2, y, kcol_dato(), r->hora);
        kvga_texto_en(12, y, kcol_dato(), r->metodo);
        kvga_texto_en(20, y, kcol_dato(), r->ruta);
        w_u32_str((uint32_t)r->codigo, num);
        kvga_texto_en(63, y, r->codigo < 300 ? kcol_ok() : kcol_aviso(), num);
        w_u32_str(r->bytes, num);
        kvga_texto_en(71, y, kcol_dato(), num);
    }

    if (aviso && aviso[0]) barra_abajo(aviso, 1);
    else barra_abajo("ESC: Apagar | F: Seguir en segundo plano | N: Página de ejemplo | E: Editar", 0);
    cambios = 0;
}

/* Pide un texto en la barra inferior (para la tecla E). 0 = cancelado */
static int pedir_en_barra(const char *etiqueta, char *buf, int max) {
    int len = w_len(buf);
    while (1) {
        char linea[90];
        w_cpy(linea, etiqueta, sizeof(linea));
        int l = w_len(linea);
        w_cpy(linea + l, buf, sizeof(linea) - l);
        barra_abajo(linea, 1);
        kset_cursor(1 + l + len, 24);
        int k = teclado_getkey();
        if (k == KEY_ESC) return 0;
        if (k == KEY_ENTER) return len > 0;
        if (k == KEY_BS) { if (len > 0) buf[--len] = '\0'; continue; }
        if (k >= 32 && k < 256 && k != 127 && len < max - 1) { buf[len++] = (char)k; buf[len] = '\0'; }
    }
}

/* Abre el editor de ArgosOS para un archivo dado por su ruta web */
static const char *editar_por_ruta(const char *ruta) {
    static char copia[96];
    w_cpy(copia, ruta, sizeof(copia));
    char *nombre = copia;
    for (char *q = copia; *q; q++) if (*q == '/') nombre = q + 1;
    if (!nombre[0]) return "Escribe el nombre de un archivo, no de una carpeta.";
    char padre_ruta[96];
    int lp = (int)(nombre - copia);
    for (int i = 0; i < lp; i++) padre_ruta[i] = copia[i];
    padre_ruta[lp] = '\0';
    int16_t padre; uint8_t t;
    if (fs_buscar_ruta(padre_ruta, &padre, &t) != 0 || t != NODO_DIR) return "Esa carpeta no existe.";
    int16_t antes = fs_dir_actual_id();
    if (fs_ir_a_dir(padre) != 0) return "No se puede entrar a esa carpeta.";
    int r = fs_edit(nombre);
    fs_ir_a_dir(antes);
    return r == 0 ? "Archivo guardado en ArgosOS. Pulsa F5 en el navegador para ver el cambio."
                  : "No se pudo abrir ese archivo (¿Modo Invitado o sin permiso w?).";
}

/* ======================================================================
 *  Mejora 8: el servidor como proceso en segundo plano
 * ====================================================================== */

/* El turno del servidor. Lo llama reloj_hlt() cada vez que la CPU va a
 * quedar ociosa (como mucho 100 veces por segundo). Es corto: revisa la
 * tarjeta de red, responde lo que haya y devuelve el control. */
static void tarea_fondo(void) {
    if (!servidor_activo || en_servidor || net_ocupada()) return;
    en_servidor = 1;
    uint32_t paquetes = net_paquetes_recibidos();
    uint32_t t0 = reloj_ticks();
    net_procesar_paquetes();          /* llegan segmentos -> servidor_web_rx() */
    servidor_tick();                  /* reenvíos y limpieza */
    if (slot_pcb >= 0 && (net_paquetes_recibidos() != paquetes || conexiones_abiertas() > 0)) {
        /* Hubo trabajo. Como en la Clase 13: llegó el dato (paquete) ->
         * Bloqueado -> Listo -> Ejecución, y al terminar el turno vuelve a
         * Bloqueado (esperando el siguiente paquete). Se anota en su PCB. */
        proc_fondo_estado(slot_pcb, PROC_LISTO);
        proc_fondo_estado(slot_pcb, PROC_EJEC);
        proc_fondo_sumar_tics(slot_pcb, (reloj_ticks() - t0) + 1u);
        proc_fondo_estado(slot_pcb, PROC_BLOQ);
        turnos_con_trabajo++;
    }
    en_servidor = 0;
}

/* Enciende el servidor (sin pantalla). 0 = listo, -1 = no hay red. */
static int encender(void) {
    if (servidor_activo) return 0;
    if (!net_tiene_ip() && (!net_listo() || net_dhcp(1) != 0)) return -1;
    for (int i = 0; i < MAX_CONEX; i++) conex[i].estado = C_LIBRE;
    servidor_activo = 1;
    turnos_con_trabajo = 0;
    cambios = 1;
    slot_pcb = proc_fondo_crear("servidor_web");
    if (slot_pcb >= 0) {
        proc_fondo_estado(slot_pcb, PROC_BLOQ);      /* NUEVO -> BLOQUEADO (espera paquetes) */
        pcb_t lista[MAX_PROCS];
        int n = proc_obtener_snapshot(lista, MAX_PROCS);
        for (int i = 0; i < n; i++)
            if (w_igual(lista[i].nombre, "servidor_web")) pid_servidor = lista[i].pid;
    }
    reloj_agregar_tarea_ociosa(tarea_fondo);
    audit_registrar(LOG_INFO, kernel_usuario_corto(), "WEB", "Servidor web encendido (puerto 80)");
    return 0;
}

static void apagar(void) {
    if (!servidor_activo) return;
    reloj_quitar_tarea_ociosa(tarea_fondo);   /* Mejora 9: hay varias tareas */
    for (int i = 0; i < MAX_CONEX; i++) {
        if (conex[i].estado != C_LIBRE)
            net_tcp_enviar(conex[i].ip, SERVIDOR_WEB_PUERTO, conex[i].puerto, conex[i].snd_nxt, 0, TCP_RST, 0, 0, 0, 0);
        conex[i].estado = C_LIBRE;
    }
    servidor_activo = 0;
    if (slot_pcb >= 0) proc_fondo_liberar(slot_pcb);
    slot_pcb = -1;
    audit_registrar(LOG_INFO, kernel_usuario_corto(), "WEB", "Servidor web apagado");
}

int servidor_web_activo(void) {
    return servidor_activo;
}

static void ejecutar_servidor(void) {
    const char *aviso = 0;

    if (!servidor_activo && !net_tiene_ip()) {
        kvga_barra_titulo("ARGOS - SERVIDOR WEB (Módulo 11)");
        kvga_limpiar_area(1, 23, kcol_fondo());
        kvga_texto_en(3, 3, kcol_fondo(), "Pidiendo una IP a VirtualBox (DHCP)...");
        if (!net_listo() || net_dhcp(1) != 0) {
            kvga_texto_en(3, 5, kcol_aviso(), "No hay red. En VirtualBox: Configuración -> Red -> Adaptador 1 = NAT");
            kvga_texto_en(3, 6, kcol_aviso(), "con tarjeta Intel PRO/1000 MT Desktop. Luego vuelve a intentar.");
            barra_abajo("Pulsa cualquier tecla para volver", 1);
            teclado_getkey();
            return;
        }
    }

    if (!servidor_activo) encender();
    else aviso = "El servidor ya estaba encendido en segundo plano.";
    cambios = 1;
    kvga_cursor_visible(0);

    uint32_t ult_dibujo = 0;
    int seguir_en_fondo = 0;
    while (1) {
        en_servidor = 1;
        net_procesar_paquetes();     /* llegan segmentos -> servidor_web_rx() */
        servidor_tick();             /* reenvíos y limpieza */
        en_servidor = 0;

        if (cambios && reloj_ticks() - ult_dibujo >= 10) {   /* máx. 10 dibujos por segundo */
            dibujar(aviso);
            aviso = 0;
            ult_dibujo = reloj_ticks();
        }

        int k = teclado_poll_key();
        if (k == KEY_ESC) break;
        if (k == 'f' || k == 'F') { seguir_en_fondo = 1; break; }   /* Mejora 8 */
        if (k == 'n' || k == 'N') {
            const char *err = 0;
            int r = crear_ejemplo(&err);
            if (r < 0) aviso = err ? err : "No se pudo crear la página de ejemplo.";
            else if (r == 0) aviso = "Prueba.html, estilos.css y script.js ya existían (no se cambiaron).";
            else aviso = "Listo: Prueba.html, estilos.css y script.js creados en la raíz.";
            cambios = 1;
        } else if (k == 'e' || k == 'E') {
            static char ruta[64];
            url_principal(ruta, sizeof(ruta));
            if (w_igual(ruta, "/")) w_cpy(ruta, "/Prueba.html", sizeof(ruta));
            kvga_cursor_visible(1);
            if (pedir_en_barra("Archivo a editar (Enter = abrir, ESC = cancelar): ", ruta, sizeof(ruta)))
                aviso = editar_por_ruta(ruta);
            kvga_cursor_visible(0);
            cambios = 1;
        }
        reloj_hlt();                 /* esperar el siguiente tic (10 ms) */
    }

    kvga_cursor_visible(1);
    if (!seguir_en_fondo) apagar();   /* ESC: apagar y cerrar las conexiones que queden */
}

void servidor_web_abrir_desde_menu(void) {
    ejecutar_servidor();
}

/* Consola: servidor | servidor ejemplo | servidor ayuda */
void servidor_web_cmd(const char *args) {
    while (*args == ' ') args++;
    if (w_igual(args, "ejemplo")) {
        const char *err = 0;
        int r = crear_ejemplo(&err);
        if (r < 0) { kprint("Error: "); kprint(err ? err : "no se pudo crear"); kprint("\n"); }
        else if (r == 0) kprint("Prueba.html, estilos.css y script.js ya existían en la raíz.\n");
        else kprint("Creados en la raíz: Prueba.html, estilos.css y script.js. Usa: servidor\n");
        return;
    }
    /* Mejora 8: segundo plano */
    if (w_igual(args, "fondo") || w_igual(args, "iniciar")) {
        if (servidor_activo) { kprint("El servidor web ya está encendido. Mira: servidor estado\n"); return; }
        kprint("Encendiendo el servidor web en segundo plano...\n");
        if (encender() != 0) {
            kprint("Error: no hay red. En VirtualBox: Red -> Adaptador 1 = NAT (Intel PRO/1000 MT).\n");
            return;
        }
        kset_color(0x0A); kprint("Servidor web en segundo plano (PID "); kprint_dec(pid_servidor); kprint(").\n");
        kset_color(0x07);
        kprint("En Windows abre: http://localhost:47880/   |   ver: servidor estado, ps\n");
        kprint("Para pasar archivos de Windows a ArgosOS: http://localhost:47880/subir\n");
        kprint("Puedes seguir usando ArgosOS. Para apagarlo: servidor detener\n");
        return;
    }
    if (w_igual(args, "detener") || w_igual(args, "apagar") || w_igual(args, "parar")) {
        if (!servidor_activo) { kprint("El servidor web ya estaba apagado.\n"); return; }
        apagar();
        kprint("Servidor web apagado.\n");
        return;
    }
    if (w_igual(args, "estado")) {
        char num[12];
        kset_color(0x0D); kprint("=== Servidor web (Módulo 11 + Mejora 8) ===\n"); kset_color(0x07);
        kprint("  Estado      : ");
        if (servidor_activo) { kset_color(0x0A); kprint("encendido, en segundo plano (PID "); kprint_dec(pid_servidor); kprint(")"); }
        else { kset_color(0x0C); kprint("apagado (enciende con: servidor fondo)"); }
        kset_color(0x07); kprint("\n");
        kprint("  Dirección   : http://localhost:47880/  (puerto 80 de ArgosOS)\n");
        kprint("  Peticiones  : "); kprint_dec(total_peticiones);
        kprint("   Bytes enviados: "); kprint_dec(total_bytes);
        kprint("   Conexiones abiertas: "); kprint_dec((uint32_t)conexiones_abiertas()); kprint("\n");
        kprint("  Turnos con trabajo en segundo plano: "); kprint_dec(turnos_con_trabajo); kprint("\n");
        if (reg_num > 0) {
            kprint("  Últimas peticiones:\n");
            int desde = reg_num > 5 ? reg_num - 5 : 0;
            for (int i = desde; i < reg_num; i++) {
                kprint("    "); kprint(registro[i].hora); kprint("  "); kprint(registro[i].metodo); kprint(" ");
                kprint(registro[i].ruta); kprint("  -> ");
                w_u32_str((uint32_t)registro[i].codigo, num); kprint(num); kprint("\n");
            }
        }
        return;
    }
    if (args[0]) {
        kprint("Uso: servidor            pantalla del servidor (ESC apaga, F lo deja de fondo)\n");
        kprint("     servidor fondo      lo enciende en segundo plano y sigues usando ArgosOS\n");
        kprint("     servidor estado     muestra si está encendido y las últimas peticiones\n");
        kprint("     servidor detener    lo apaga\n");
        kprint("     servidor ejemplo    crea Prueba.html, estilos.css y script.js\n");
        kprint("En Windows abre: http://localhost:47880/Prueba.html\n");
        kprint("Subir archivos desde Windows: http://localhost:47880/subir\n");
        return;
    }
    ejecutar_servidor();
    kclear();
    if (servidor_activo) {
        kset_color(0x0A); kprint("El servidor web sigue encendido en segundo plano (PID ");
        kprint_dec(pid_servidor); kprint(").\n"); kset_color(0x07);
        kprint("Mira su estado con: servidor estado (o ps). Apágalo con: servidor detener\n");
    }
}
