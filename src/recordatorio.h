#ifndef RECORDATORIO_H
#define RECORDATORIO_H
#include <stdint.h>

/* Mejora 4 (Clases 13 y 14): recordatorios en segundo plano con la IRQ0 */
void recordatorio_init(void);
void recordatorio_tick_segundo(uint32_t ahora);
void recordatorio_mostrar_pendientes(void);
void recordatorio_cmd(const char *args);

/* Mejora 9: aviso corto en la barra de arriba (lo usa la cola de descargas) */
void recordatorio_avisar(const char *texto);
void recordatorio_avisar_de(const char *quien, const char *texto);   /* Mejora 16 */

#endif
