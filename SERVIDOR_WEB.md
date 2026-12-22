# Módulo 11: servidor web de ArgosOS (14 de diciembre de 2026)

**Objetivo:** guardar una página web (`Prueba.html` con su CSS y su
JavaScript) dentro del disco de ArgosOS y abrirla desde el navegador de
Windows, fuera de la máquina virtual.

**Resultado:** en ArgosOS se abre *Internet → 7. Servidor Web* (o el comando
`servidor`) y en Windows se escribe en el navegador:

```
http://localhost:47880/Prueba.html
```

Se probó en QEMU con Google Chrome: la página carga con sus estilos y el
JavaScript funciona (contador, reloj y cambio de color).

**Clases relacionadas:** S11 (E/S: puertos y el driver de red), S12
(archivos y permisos `rwx`), S13 (estados de un proceso → estados de una
conexión) y S17 (comunicación entre procesos: el modelo cliente‑servidor y
el adelanto de sockets, "cambie AF_UNIX por AF_INET y el programa habla por
la red").

---

## 1. La idea: puertos y reenvío de puertos

Una dirección web tiene tres partes:

```
http://localhost:47880/Prueba.html
       |         |     |
       |         |     +-- ruta: qué archivo se pide
       |         +-------- puerto: a qué programa de esa máquina se le habla
       +------------------ máquina: localhost = esta misma computadora (Windows)
```

Un **puerto** es un número (0 a 65535) que identifica a un programa dentro de
una máquina. Las páginas web usan normalmente el puerto **80**. Así, una
máquina puede tener a la vez un servidor web (80), la pasarela de ArgosOS
(47810), etc., sin que se mezclen.

El problema: ArgosOS corre dentro de VirtualBox con red **NAT**. Su IP es
`10.0.2.15`, que existe solo dentro de la red privada que VirtualBox arma
para la máquina virtual. Windows no puede llegar a esa IP.

La solución es el **reenvío de puertos** (port forwarding) de VirtualBox:

```
 Navegador de Windows                          ArgosOS (VM)
 localhost:47880  ---->  VirtualBox (NAT)  ---->  10.0.2.15:80
                         reenvía 47880 -> 80      servidor web
```

Todo lo que llega al puerto 47880 de Windows, VirtualBox lo entrega al puerto
80 de ArgosOS. Para ArgosOS, la conexión viene de `10.0.2.2` (el router
virtual de VirtualBox).

¿Por qué 47880 y no 8080? En la computadora de Jack el 8080 ya lo usa otro
programa (por eso la pasarela también pasó al 47810). 47880 es un número que
casi nadie usa y termina en "80", como el puerto web.

La regla que crea el instalador es:

```
argos-web, tcp, 127.0.0.1, 47880, (IP de la VM vacía), 80
  nombre  protocolo  IP de Windows  puerto de Windows      puerto de ArgosOS
```

En PowerShell (máquina apagada):

```powershell
VBoxManage modifyvm "ArgosOS" --natpf1 "argos-web,tcp,127.0.0.1,47880,,80"
```

Con la máquina encendida se usa `VBoxManage controlvm "ArgosOS" natpf1 "..."`.

---

## 2. Cliente y servidor

Hasta ahora ArgosOS solo era **cliente**: él abría la conexión y pedía
páginas a la pasarela (Google Académico, YouTube, navegador de texto).

Ahora también es **servidor**: se queda esperando que *otro* (el navegador de
Windows) abra la conexión, lee qué archivo le piden y lo envía.

| | Cliente (antes) | Servidor (Módulo 11) |
|---|---|---|
| Quién empieza | ArgosOS envía SYN | El navegador envía SYN |
| Puerto de ArgosOS | uno temporal (49152...) | fijo: 80 |
| Conexiones | una a la vez | hasta 8 a la vez |
| Qué envía | `GET /ruta` | el archivo pedido |

Varias conexiones a la vez son necesarias porque el navegador, al leer
`Prueba.html`, pide **al mismo tiempo** `estilos.css` y `script.js`.

---

## 3. TCP del lado del servidor (src/servidor_web.c, parte 1)

Cada conexión se guarda en una tabla, como la tabla de procesos (PCB):

```c
typedef struct {
    int      estado;       /* C_LIBRE, C_SYN_RECIBIDO, C_ABIERTA, C_RESPONDIENDO */
    uint32_t ip;           /* IP y puerto del navegador (vía NAT: 10.0.2.2) */
    uint16_t puerto;
    uint32_t iss;          /* nuestro número de secuencia inicial */
    uint32_t snd_una;      /* primer byte enviado y aún no confirmado */
    uint32_t snd_nxt;      /* siguiente byte a enviar */
    uint32_t rcv_nxt;      /* siguiente byte que esperamos del navegador */
    uint16_t mss;          /* tamaño máximo de segmento del otro lado */
    ...
    char     pet[PET_MAX];   /* la petición HTTP que llega */
    char     resp[RESP_MAX]; /* la respuesta: cabecera + archivo */
} conexion_t;

static conexion_t conex[MAX_CONEX];   /* MAX_CONEX = 8 */
```

Diagrama de estados de una conexión (igual que los estados de un proceso en
S13, pero para una conexión):

```
 LIBRE --SYN--> SYN_RECIBIDO --ACK--> ABIERTA --petición completa--> RESPONDIENDO
   ^            (enviamos SYN+ACK)            (esperamos "GET ...")   (datos + FIN)
   |                                                                      |
   +-------------------- FIN confirmado / RST / 10 s sin actividad -------+
```

**Saludo de tres pasos.** Cuando llega un SYN, se toma una casilla libre y se
responde SYN+ACK. La opción MSS del SYN dice el tamaño máximo de cada pedazo:

```c
if (fl & TCP_SYN) {
    ...
    c = casilla_nueva();
    c->estado  = C_SYN_RECIBIDO;
    c->iss     = 0x41520000u ^ (reloj_ticks() * 2654435761u);
    c->snd_nxt = c->iss + 1;
    c->rcv_nxt = seq + 1;          /* el SYN ocupa un número de secuencia */
    ...
    enviar_synack(c);
}
```

Y cuando llega el ACK de ese SYN+ACK, la conexión queda **abierta**:

```c
if (c->estado == C_SYN_RECIBIDO) {
    if (ack != c->iss + 1) { enviar_rst(...); return; }
    c->estado  = C_ABIERTA;           /* ¡conexión establecida! */
    c->snd_una = ack;
}
```

**Envío por pedazos y reenvío.** La respuesta se corta en segmentos de hasta
MSS bytes (máx. 1400) sin pasarse de la ventana que anunció el navegador. Al
final va el FIN (cierre):

```c
static void enviar_pendiente(conexion_t *c) {
    uint32_t fin = seq_fin(c);                 /* iss + 1 + largo de la respuesta */
    while (seq_mayor(fin, c->snd_nxt)) {
        uint32_t en_vuelo = c->snd_nxt - c->snd_una;
        if (en_vuelo >= c->ventana_rem) return;  /* ventana llena: esperar ACK */
        ...
        net_tcp_enviar(c->ip, 80, c->puerto, c->snd_nxt, c->rcv_nxt,
                       TCP_ACK | TCP_PSH, MI_VENTANA, c->resp + off, n, 0);
        c->snd_nxt += n;
    }
    if (!c->fin_enviado && c->snd_nxt == fin) { /* todo enviado: FIN */ ... }
}
```

Si en 1 segundo no llega el ACK, se vuelve a enviar desde el último byte
confirmado (`snd_una`). Se probó en QEMU perdiendo a propósito 1 de cada 4
segmentos: el archivo llegó completo e idéntico (tardó 1 s más).

```c
} else if (ahora - c->t_envio > T_REENVIO) {   /* T_REENVIO = 100 tics = 1 s */
    if (++c->reenvios > MAX_REENVIOS) { liberar(c); continue; }
    c->snd_nxt = c->snd_una;       /* volver al último byte confirmado */
    ...
    enviar_pendiente(c);
}
```

**Cambio en net.c.** La pila de red ya existía (Módulo 5). Se agregaron dos
cosas:

1. `net_tcp_enviar()`: envía un segmento TCP con puertos y números de
   secuencia dados a mano (el cliente usaba variables globales de su única
   conexión; el servidor tiene 8).
2. Todo segmento que llega al puerto 80 se entrega al servidor:

```c
static void manejar_tcp_rx(uint32_t src_ip, const uint8_t *p, int len) {
    ...
    /* Módulo 11: lo que llega al puerto 80 es para el servidor web */
    if (ntohs(t->dst_port) == SERVIDOR_WEB_PUERTO) {
        servidor_web_rx(src_ip, p, len);
        return;
    }
    ...
```

---

## 4. HTTP: de la petición al archivo (parte 2)

El navegador envía un texto como este:

```
GET /Prueba.html HTTP/1.1
Host: localhost:47880
User-Agent: Mozilla/5.0 ...
(línea vacía)
```

El servidor espera la línea vacía (`\r\n\r\n`), toma el método y la ruta,
busca el archivo en TIC340FS y responde:

```
HTTP/1.1 200 OK
Server: ArgosOS-Modulo11
Content-Type: text/html; charset=utf-8
Content-Length: 916
Cache-Control: no-cache
Connection: close
(línea vacía)
<!DOCTYPE html> ...
```

- **Content-Type** le dice al navegador qué es: `text/html` (página),
  `text/css` (estilos) o `text/javascript` (programa). Se elige por la
  extensión del nombre.
- **Cache-Control: no-cache**: el navegador vuelve a pedir el archivo cada
  vez, así un cambio hecho en ArgosOS se ve con solo pulsar F5.
- **Connection: close**: una petición por conexión (más simple).

Códigos de respuesta:

| Código | Cuándo |
|---|---|
| 200 | El archivo existe y tiene permiso `r` |
| 301 | Se pidió una carpeta sin `/` al final (`/sitio` → `/sitio/`) |
| 403 | El archivo existe pero no tiene permiso de lectura (`chmod`, S12) |
| 404 | No existe en el disco |
| 405 | Método distinto de GET o HEAD |

Si se pide una carpeta (por ejemplo `/`), se entrega su `index.html`; si no
tiene, una lista con enlaces a sus archivos.

**Buscar una ruta en TIC340FS (src/fs.c).** El navegador pide rutas completas
desde la raíz. Se recorre el árbol de nodos usando el campo `padre`, igual que
`cd`, pero sin cambiar la carpeta del usuario:

```c
int fs_buscar_ruta(const char *ruta, int16_t *id_out, uint8_t *tipo_out) {
    int16_t actual = -1;                 /* empezamos en la raíz */
    uint8_t tipo = NODO_DIR;
    ...
            if (k > 0) {                 /* terminó un nombre: bajar un nivel */
                parte[k] = '\0';
                if (tipo != NODO_DIR) return -1;
                int i = buscar(parte, actual);
                if (i == -1) return -1;
                actual = (int16_t)i;
                tipo = nodos[i].tipo;
                k = 0;
            }
    ...
}
```

**Tildes.** El teclado de ArgosOS guarda "á" como **un byte** (código VGA
`0xA0`). Los navegadores esperan **UTF‑8**, donde "á" son **dos bytes**
(`0xC3 0xA1`). Al enviar se convierte con la misma tabla que usan
`teclado.c` y `kernel.c`; si no se hiciera, la página mostraría "�".

```c
static const uint8_t tabla_vga[] = { 0xA0, 0x82, 0xA1, 0xA2, 0xA3, ... }; /* á é í ó ú ... */
static const uint8_t tabla_u8a[] = { 0xC3, 0xC3, 0xC3, 0xC3, 0xC3, ... };
static const uint8_t tabla_u8b[] = { 0xA1, 0xA9, 0xAD, 0xB3, 0xBA, ... };
```

---

## 5. El límite de 4 KB por archivo

TIC340FS guarda cada archivo en un nodo de tamaño fijo: **máximo 4096 bytes**
(4095 de texto). Cómo afecta:

- **Cada archivo** (HTML, CSS o JS) puede tener hasta 4 KB, pero una página
  puede usar **varios archivos**. Por eso el ejemplo separa la página en
  `Prueba.html` + `estilos.css` + `script.js` (unos 900 bytes cada uno): en
  total la página puede pasar de 4 KB.
- Si un archivo crece, se puede partir: `estilos.css` y `estilos2.css`, o
  `script.js` y `script2.js`, cada uno con su `<link>` o `<script>`.
- Al enviar, las tildes pasan de 1 a 2 bytes, así que la respuesta puede
  medir hasta ~8 KB. El búfer de cada conexión es de 12 KB y alcanza.
- El disco tiene 128 nodos (archivos + carpetas) en total.
- Solo texto: TIC340FS guarda texto (termina en byte 0), así que no se pueden
  guardar imágenes PNG o JPG. Sí funcionan dibujos **SVG** (son texto),
  colores y degradados de CSS, y emojis escritos con su código HTML
  (por ejemplo `&#128512;`).

---

## 6. Cómo usarlo

**Modo Fácil:** Internet → *7. Servidor Web*.

- **N**: crea la página de ejemplo (`Prueba.html`, `estilos.css`,
  `script.js`) en la raíz. No pisa archivos que ya existan.
- **E**: abre el editor de ArgosOS con el archivo (por defecto
  `/Prueba.html`). Se guarda con ESC → Sí, y en Windows se pulsa F5.
- **ESC**: apaga el servidor.

La pantalla muestra la dirección que hay que abrir, las páginas `.html` del
disco, la IP de ArgosOS y una tabla con cada petición (hora, método, ruta,
código y bytes).

**Consola:**

```
servidor ejemplo     crea Prueba.html, estilos.css y script.js
servidor             enciende el servidor (ESC lo apaga)
```

**En Windows:** `http://localhost:47880/Prueba.html` y, para ver todos los
archivos, `http://localhost:47880/`.

**Importante:** en su primera versión, el servidor atendía solo mientras su
pantalla estaba abierta. Desde la Mejora 8 puede seguir en segundo plano
(`servidor fondo`) y desde la Mejora 17 es un proceso con su propio turno de
CPU (ver MEJORA_17_MULTITAREA.md).

---

## 7. Instalador de Windows

- `Instalar_ArgosOS.bat` ahora también crea la regla `argos-web` en la
  máquina "ArgosOS" (apagada o encendida) y avisa si otro programa ocupa el
  puerto 47880.
- `Activar_servidor_web.bat` (nuevo) pone la misma regla en **todas** las
  máquinas con red NAT, por ejemplo "Proyecto SO".
- A mano: VirtualBox → Configuración → Red → Adaptador 1 (NAT) → Avanzado →
  Reenvío de puertos → **+** → TCP, IP anfitrión `127.0.0.1`, puerto
  anfitrión `47880`, IP invitado vacía, puerto invitado `80`.

---

## 8. Pruebas realizadas (QEMU, con el mismo reenvío de puertos)

QEMU se arrancó con `-nic user,model=e1000,hostfwd=tcp:127.0.0.1:47880-:80`,
que es el equivalente de la regla de VirtualBox.

| Prueba | Resultado |
|---|---|
| Chrome abre `/Prueba.html` | Carga HTML + CSS + JS; contador y reloj funcionan |
| `curl` de `/estilos.css` y `/script.js` | 200 con `text/css` y `text/javascript` |
| 40 peticiones, 10 a la vez | 40 respuestas 200 |
| Perder 1 de cada 4 segmentos (versión de prueba) | Archivo idéntico, 1 s más lento |
| Archivo con 1400 tildes | Llega en UTF‑8 correcto |
| `/noexiste.html`, `chmod 200`, POST | 404, 403 y 405 |
| `/sitio` | 301 a `/sitio/` y lista de la carpeta |
| Tecla E → editar → F5 | El navegador muestra el cambio |

Archivos nuevos o cambiados: `src/servidor_web.c` y `.h` (nuevos),
`src/net.c`, `src/net.h`, `src/fs.c`, `src/fs.h`, `src/ui.c`, `src/kernel.c`,
`Makefile`, `nube/windows/instalar_argos.ps1`, `LEEME.txt`,
`Activar_servidor_web.bat` y `activar_servidor_web.ps1` (nuevos).
