#ifndef DESCARGAS_H
#define DESCARGAS_H
#include <stdint.h>

/* Mejora 9 (Clases 13 y 17): cola de descargas en segundo plano.
 * El usuario (productor) deja páginas y PDF en un búfer de 6 lugares y
 * sigue usando ArgosOS; el proceso "descargas" (consumidor) las baja una
 * por una y las guarda en la carpeta /Descargas. El búfer está protegido
 * con tres semáforos: vacios, llenos y mutex. */

#define DESC_N 6          /* lugares del búfer (tamaño de la cola) */

#define DESC_WEB 0        /* página web (texto)        */
#define DESC_PDF 1        /* documento PDF (texto)     */

void descargas_init(void);

/* Productor. ref = dirección escrita (por_id = 0) o ID corto de la
 * pasarela (por_id = 1). Devuelve 0 = en cola, 1 = cancelado con Esc,
 * -1 = error (texto en *err_out). */
int  descargas_encolar(int tipo, int por_id, const char *ref, const char *titulo, const char **err_out);

int  descargas_en_cola(void);          /* pedidos esperando en el búfer */
int  descargas_trabajando(void);       /* 1 = el consumidor baja algo ahora */
void descargas_pausa_video(int on);    /* YouTube usa la red: el consumidor espera */

void descargas_pantalla(void);         /* Modo Fácil */
void descargas_cmd(const char *args);  /* consola: descargas [ver|sem|pausa|seguir|limpiar] */
void descargar_cmd(const char *args);  /* consola: descargar <dirección> */

#endif
