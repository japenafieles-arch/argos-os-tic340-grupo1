# Mejoras 14 a 16 de ARGOS OS (22 de diciembre de 2026)

Tres mejoras para el uso diario: **más archivos** (512 en vez de 128), un
**editor que perdona errores** (deshacer, buscar y reemplazar) y **pasar
archivos de Windows a ArgosOS** desde el navegador. Cada una está en su commit:

```
b58dd2f Mejora 16: subir archivos desde el navegador de Windows (Clases 11 y 12)
f6660d2 Mejora 15: deshacer, rehacer, buscar y reemplazar en el editor (Clase 5, pila)
28f0206 Mejora 14: 512 archivos y carpetas sin perder los discos guardados (Clase 12)
```

| Mejora | Clase | Qué gana el usuario | Archivos |
|---|---|---|---|
| 14. 512 archivos y carpetas | S12 (superbloque, tabla de nodos, FAT) y S09 (tablas de páginas) | Cuatro veces más espacio, sin perder lo guardado | `fs.c`, `fs.h`, `mem.c`, `linker.ld` |
| 15. Deshacer, buscar y reemplazar | S05 (pila: push y pop) | Un error al escribir se revierte con Ctrl+Z | `deshacer.c` (nuevo), `fs.c`, `teclado.c` |
| 16. Subir archivos desde Windows | S11 (E/S y búferes) y S12 (archivos y permisos) | Botón "Subir archivo" en el navegador | `servidor_web.c`, `recordatorio.c`, `kernel.c` |

---

## Mejora 14: 512 archivos y carpetas

### El problema

TIC340FS tenía una tabla de 128 nodos, y cada archivo o carpeta gasta uno.
La tabla termina justo antes de la FAT, así que no podía crecer en su lugar.
Mover la FAT habría dejado ilegibles los discos que ya existen.

### La solución

Una **segunda tabla** al final del disco. Todo lo anterior queda donde estaba:

```
LBA 1     2..1036         1040..1044  1048..2071   2080..2082   2088..5543
+-------+---------------+-----------+------------+------------+-----------------+
| super | nodos 0..127  |    FAT    |  bloques   | cabecera   | nodos 128..511  |
+-------+---------------+-----------+------------+------------+-----------------+
 \______ igual que en los discos anteriores _____/ \______ Mejora 14 __________/
```

La cabecera de la segunda tabla es como otro superbloque: firma, suma de
control y un **mapa de bits** con un bit por nodo (1 = en uso):

```c
typedef struct {
    char     firma[8];                  /* "TIC340EX" */
    uint32_t num_nodos;                 /* 384 */
    uint32_t tam_nodo;                  /* sizeof(nodo_t) */
    uint32_t checksum;                  /* suma de los nodos extra en uso */
    uint8_t  mapa[MAPA_EXTRA_BYTES];    /* bit k = nodo 128 + k en uso */
} cab_extra_t;
```

Gracias al mapa, al arrancar solo se leen los nodos ocupados:

```c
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
```

**¿Y los discos viejos?** No tienen la firma `TIC340EX`, así que la segunda
tabla empieza vacía y los 128 nodos de siempre se leen igual.

### El kernel pasó de 4 MB

Los nodos viven en la RAM: 512 x 4140 bytes son unos 2 MB, y el kernel ya no
cabía en los 4 MB mapeados. Una tabla de páginas tiene 1024 entradas x 4 KB =
4 MB (Clase 9), así que ahora se usan **dos** tablas (8 MB):

```c
    for (int i = 0; i < TABLAS_IDENTIDAD * 1024; i++)
        tabla_identidad[i] = ((uint32_t)i * 4096u) | PG_P | PG_RW;
    for (int t = 0; t < TABLAS_IDENTIDAD; t++)
        dir_paginas[t] = (uint32_t)&tabla_identidad[t * 1024] | PG_P | PG_RW;
```

### Un error que apareció en el camino

El comando `mem seg` escribe "ARGOS" en la dirección 0x00300100 para mostrar
la traducción de direcciones. El kernel había crecido hasta ahí, y esa
dirección caía **dentro de la tabla de nodos**: con unos 100 archivos o más,
el comando dañaba uno. Ahora el segmento de demostración está en 0x00700000 y
`linker.ld` no deja compilar si el kernel llega hasta ahí.

### Cómo probarlo

`df` muestra los nodos usados de 512 y dónde está cada zona del disco.

![df con 512 nodos](capturas/s8_df_512.png)

### Límites

- El tamaño máximo por archivo sigue siendo 32 KB, y hay 512 KB de bloques
  para la parte de los archivos que pasa de 4 KB.
- **No vuelvas a una ISO anterior si ya tienes más de 128 archivos.** La ISO
  vieja no ve los nuevos, y si guarda, los nuevos de más de 4 KB quedan
  cortados en 4 KB.

---

## Mejora 15: deshacer, buscar y reemplazar en el editor

| Tecla | Qué hace |
|---|---|
| **Ctrl+Z** | Deshace el último cambio (palabra por palabra) |
| **Ctrl+Y** | Rehace lo que se deshizo |
| **Ctrl+F** | Busca un texto, sin distinguir mayúsculas |
| **F3** | Va a la siguiente coincidencia |
| **Ctrl+R** | Reemplaza: en cada una pregunta **S** (sí), **N** (no) o **T** (todas) |

### Cómo funciona Ctrl+Z (`src/deshacer.c`)

Es una **pila** (Clase 5: último en entrar, primero en salir). Guardar una
copia del texto por cada tecla gastaría 32 KB cada vez. En su lugar se anota
qué cambió: en qué posición, qué bytes se quitaron y cuáles se pusieron.

```c
typedef struct {
    int pos;       /* dónde fue el cambio */
    int quitados;  /* bytes que había */
    int puestos;   /* bytes nuevos */
    int ini;       /* dónde empiezan en el almacén (primero quitados, luego puestos) */
    int tipo;
} cambio_t;
```

Todos los cambios del editor pasan por `des_cambiar()`, que hace el **push**:

```c
int des_cambiar(char *buf, int *len, int max, int pos, int quitar,
                const char *txt, int n, int tipo) {
    if (*len - quitar + n > max) return -1;
    if (quitar == 0 && n == 0) return 0;
    n_total = n_des;                                   /* lo que se podía rehacer ya no sirve */
    if (!juntar(buf, pos, quitar, txt, n, tipo)) {
        hacer_sitio(quitar + n);
        cambio_t *c = &cambios[n_des];                 /* push */
        c->pos = pos;
        c->quitados = quitar;
        c->puestos = n;
        c->ini = fin_almacen(n_des);
        c->tipo = tipo;
        for (int i = 0; i < quitar; i++) almacen[c->ini + i] = buf[pos + i];
        for (int i = 0; i < n; i++) almacen[c->ini + quitar + i] = txt[i];
        n_des++;
        n_total = n_des;
    }
    aplicar(buf, len, pos, quitar, txt, n);
    return 0;
}
```

Deshacer es el **pop**: quita lo que se puso y devuelve lo que se quitó. El
cambio no se borra de la pila, por eso Ctrl+Y puede rehacerlo:

```c
int des_deshacer(char *buf, int *len, int *cur) {
    if (n_des == 0) return 0;
    cambio_t *c = &cambios[--n_des];                   /* pop (queda encima, para rehacer) */
    aplicar(buf, len, c->pos, c->puestos, almacen + c->ini, c->quitados);
    *cur = c->pos + c->quitados;
    return 1;
}
```

Las letras seguidas se juntan en un solo cambio por palabra (`juntar()`). Se
recuerdan hasta 1024 cambios; si se llena, se olvidan los más viejos.

### Reemplazar todas

Se arma aparte el tramo completo y se aplica como **un solo cambio**. Así un
solo Ctrl+Z las deshace todas:

```c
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
```

![Atajos del editor](capturas/s1_editor_atajos.png)
![Deshacer](capturas/s2_editor_deshacer.png)
![Buscar](capturas/s3_editor_buscar.png)
![Reemplazar pregunta en cada una](capturas/s4_editor_reemplazar.png)
![Reemplazadas todas](capturas/s5_editor_reemplazadas.png)

### Límites

- El historial empieza vacío cada vez que se abre un archivo.
- La búsqueda admite hasta 40 letras y distingue tildes ("cancion" no
  encuentra "canción").

---

## Mejora 16: subir archivos desde Windows

### Cómo se usa

1. En ArgosOS: *Internet → 7. Servidor Web* (o `servidor fondo` en la consola).
2. En Windows, abrir en el navegador **http://localhost:47880/subir**
3. Pulsar **Subir archivo** o arrastrar los archivos a la página.

El archivo se guarda en el disco en ese momento, y arriba en ArgosOS aparece
el aviso verde *RECIBIDO DE WINDOWS*. Para subir a una carpeta, primero se
entra en ella desde la misma página. Si ya hay un archivo con ese nombre,
pregunta antes de reemplazarlo.

![Página para subir](capturas/s6_subir_navegador.png)
![Aviso en ArgosOS](capturas/s7_aviso_recibido.png)

### Cómo funciona (`src/servidor_web.c`, PARTE 5)

```
Navegador                                   ArgosOS
PUT /Colegio/nota.txt  +  1200 bytes  --->  C_ABIERTA:  lee la cabecera
   (en varios segmentos TCP)                C_SUBIENDO: junta los bytes en un búfer
                                            ¿llegaron los 1200? -> convierte y guarda
<---  201 Created
```

El navegador usa el método **PUT** de HTTP ("guarda esto en esta ruta"):

```js
let r = await fetch(ruta, { method: 'PUT', body: archivo });
```

ArgosOS va juntando los segmentos en un búfer (Clase 11) y cuenta los bytes:

```c
static void subida_datos(conexion_t *c, const uint8_t *d, int n) {
    for (int i = 0; i < n && c->sub_llegaron < c->sub_total; i++) {
        if (subida_de == c && c->sub_llegaron < SUBIDA_MAX) sub_buf[c->sub_llegaron] = d[i];
        c->sub_llegaron++;                   /* lo que no cabe se cuenta y se descarta */
    }
}
```

Solo guarda cuando llegó **completo**. Si la conexión se corta a la mitad, en
el disco no queda nada a medias. Antes de guardar revisa los permisos, igual
que en la consola:

```c
    if (!kernel_sesion_abierta()) { subida_responder(c, 403, "Primero inicia sesión en ArgosOS"); return; }
    if (fs_get_rol() == ROL_INVITADO) {
        audit_registrar(LOG_ALERT, kernel_usuario_corto(), "DENEGADO", "Invitado: subida desde el navegador");
        subida_responder(c, 403, "En ArgosOS está abierto el Modo Invitado (solo lectura)");
        return;
    }
```

Windows guarda las tildes en UTF-8 o en ANSI, y ArgosOS en código VGA (1 byte
por letra). `subida_a_vga()` reconoce los dos y convierte. Los símbolos que
ArgosOS no tiene (emojis, comillas “ ”) se escriben con su código en los
`.html`, `.js` y `.css`, para que la página se vea igual en Windows; en los
`.txt` quedan como `?` y la página avisa cuántos fueron.

| Respuesta | Cuándo |
|---|---|
| 201 / 200 | Guardado / reemplazado |
| 400 | Nombre no válido (más de 32 letras o con espacios) |
| 403 | Modo Invitado, sin iniciar sesión, la Papelera o `usuarios.txt` |
| 409 | Ya existe: la página pregunta si se reemplaza |
| 413 | Pasa de 32 KB |
| 415 | No es texto (una foto, un Word, un PDF) |
| 507 | No queda espacio |

La página cambia los espacios y signos del nombre por `_` y lo corta a 32
letras: `mi tarea.txt` llega como `mi_tarea.txt`.

### Límites

- **Solo archivos de texto de hasta 32 KB.** Un Word o un PDF no: hay que
  copiar el texto a un `.txt`.
- Los tabuladores se guardan como 2 espacios, igual que en el editor.

---

## Qué se probó

Todo en QEMU, con la ISO de esta entrega y Google Chrome:

- Un disco creado con la ISO anterior y 120 archivos: se leen todos, y se
  crearon más hasta llegar a 512. Un programa aparte leyó el disco y
  comprobó las sumas de control.
- Volver a la ISO anterior con ese disco y regresar a la nueva.
- Deshacer y rehacer: 400 sesiones al azar (hasta 3000 cambios cada una)
  comparando con el texto original.
- Subir archivos de 0 a 32 767 bytes, con tildes UTF-8 y ANSI, seis a la vez,
  en trozos de 1 byte, con la conexión cortada, con el disco lleno, sin
  disco, en Modo Invitado y con el editor abierto.

**Sin probar:** Windows y VirtualBox reales.
