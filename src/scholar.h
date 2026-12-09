#ifndef SCHOLAR_H
#define SCHOLAR_H
#include <stdint.h>

void scholar_init(void);
void scholar_cmd(const char *args);
const char *scholar_gateway_str(void);
const char *scholar_gateway_host(void);
uint16_t    scholar_gateway_port(void);
int         scholar_gateway_en_nube(void);
void scholar_abrir_desde_menu(void);
int  scholar_probar_salud(void);
/* Cambia y guarda la pasarela ("auto", "ip:puerto" o "dominio[:puerto]") */
int  scholar_respaldo_local(void);
int  scholar_configurar_pasarela(const char *texto, const char **err_out);

#endif
