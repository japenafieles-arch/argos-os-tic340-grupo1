#ifndef NET_H
#define NET_H
#include <stdint.h>

int  net_init(void);
int  net_listo(void);
int  net_tiene_ip(void);
uint32_t net_mi_ip(void);
uint32_t net_mi_gw(void);
void net_imprimir_ip(uint32_t ip);
int  net_dhcp(int silencioso);
int  net_resolver_dns(const char *dominio, uint32_t *ip_out);
int  net_http_get(const char *host, uint16_t port, const char *ruta, char *out_buf, int max_len, int *http_code);
int  net_http_get_ex(const char *host, uint16_t port, const char *ruta, char *out_buf, int max_len, int *http_code, int cancel_esc);

/* Descarga en segundo plano (una a la vez): el video baja el tramo siguiente
 * mientras muestra el actual. Ver explicación en net.c. */
int  net_http_async_iniciar(const char *host, uint16_t port, const char *ruta, char *out_buf, int max_len);
int  net_http_async_avanzar(void);
int  net_http_async_activa(void);
int  net_http_async_resultado(int *http_code);
void net_http_async_cancelar(void);
/* Mejora 9: cola de descargas (segundo plano, cede la red al primer plano) */
int  net_http_async_iniciar_fondo(const char *host, uint16_t port, const char *ruta, char *out_buf, int max_len, uint32_t *gen_out);
int  net_http_async_es_mia(uint32_t gen);
int  net_red_ocupada_primer_plano(void);

/* Módulo 11: piezas que usa el servidor web */
void net_procesar_paquetes(void);
int      net_ocupada(void);                /* Mejora 8: 1 = net_poll en curso */
uint32_t net_paquetes_recibidos(void);    /* Mejora 8: total de tramas leídas */
int  net_tcp_enviar(uint32_t dst_ip, uint16_t src_p, uint16_t dst_p, uint32_t seq, uint32_t ack,
                    uint8_t flags, uint16_t ventana, const uint8_t *data, uint16_t dlen, int con_mss);

void net_cmd_net(const char *args);
void net_cmd_ping(const char *args);
void net_cmd_dns(const char *args);
void net_cmd_http(const char *args);

#endif
