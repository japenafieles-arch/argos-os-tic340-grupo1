# Mejoras finales de ARGOS OS (14 de diciembre de 2026)

Tres mejoras para la entrega del Proyecto de Aula (21/12/2026), cada una
apoyada en una clase de Programación de Sistemas. Siguen la numeración de
las mejoras anteriores (1 a 5) y cada una está en su propio commit:

```
git log --oneline
d986c28 Mejora 8: servidor web en segundo plano (Clase 13, procesos)
38ffb8c Mejora 7: mini base de datos con tablas simples (Clase 19, SGBD)
a3c5604 Mejora 6: archivos de hasta 32 KB con bloques encadenados (FAT, Clase 12)
```

Con `git show <commit>` se ven exactamente las líneas que cambiaron. En el
código, los comentarios `Mejora 6`, `Mejora 7` y `Mejora 8` marcan cada parte.

| Mejora | Clase | Qué gana el usuario | Archivos |
|---|---|---|---|
| 6. Archivos grandes con bloques encadenados | S12 (FAT vs inodo) | Archivos de hasta 32 KB (antes 4 KB) | `fs.c`, `fs.h`, `servidor_web.c`, `tuberia.c` |
| 7. Mini base de datos | S19 (SGBD, tablas, SQL) | Tablas para notas, inventario o listas | `basedatos.c` (nuevo), `fs.c`, `apps.c`, `kernel.c` |
| 8. Servidor web en segundo plano | S13 (procesos, estados, PCB) | La página sigue publicada mientras usas ArgosOS | `servidor_web.c`, `reloj.c`, `net.c`, `proc.c`, `ui.c` |

Las tres se unen en una demostración: las notas de la escuela se guardan en
una tabla (Mejora 7), el archivo puede crecer más allá de 4 KB (Mejora 6) y
el servidor las publica en el navegador de Windows mientras se sigue
trabajando (Mejora 8).

---

## Mejora 6: archivos de hasta 32 KB con bloques encadenados (FAT)

**Clase:** S12, diapositiva "Bloques: FAT vs inodo".

### El problema

Cada archivo vivía entero dentro de su nodo:

```c
typedef struct {
    uint8_t tipo;
    int16_t padre;
    uint32_t tam;
    uint16_t permisos;
    char nombre[MAX_NOMBRE];
    char datos[MAX_DATOS];      /* 4096: nada podía pasar de 4 KB */
} nodo_t;
```

Una página web, un informe o una tabla con muchas filas no cabían.

### La idea (igual que en la clase)

En la clase se vio la FAT: *"una tabla con la cadena"*. El directorio dice en
qué bloque empieza el archivo y la FAT dice cuál sigue:

```
Directorio: tarea.txt -> inicio 5
FAT[5] = 8
FAT[8] = 9
FAT[9] = FIN
```

En TIC340FS los primeros 4095 bytes siguen dentro del nodo (así los discos
viejos se leen igual) y lo que pasa de ahí va a bloques de 512 bytes
(1 bloque = 1 sector del disco) enlazados con una FAT:

```
 nodo (como antes)           bloques de 512 B encadenados con la FAT
 +------------------+       +-----+     +-----+     +-----+
 | primeros 4095 B  | ----> |  5  | --> |  8  | --> |  9  | --> FIN
 +------------------+       +-----+     +-----+     +-----+
 primer_bloque[nodo] = 5    FAT[5] = 8, FAT[8] = 9, FAT[9] = FIN
```

Igual que las páginas de 4 KB de la memoria (S09), los bloques tienen
tamaño fijo y el último puede quedar a medias: **fragmentación interna**.

### Las estructuras nuevas (`src/fs.h` y `src/fs.c`)

```c
#define FS_BLOQUE       512                       /* bytes por bloque */
#define FS_NUM_BLOQUES  1024                      /* 1024 x 512 B = 512 KB extra */
#define FS_EN_NODO      (MAX_DATOS - 1)           /* 4095 bytes caben en el nodo */
#define MAX_ARCHIVO     32768                     /* tamaño máximo: 32 KB por archivo */

#define FAT_LIBRE       0xFFFFu   /* bloque sin usar */
#define FAT_FIN         0xFFFEu   /* último bloque de una cadena */
#define SIN_BLOQUE      0xFFFFu   /* el archivo no usa bloques extra */

static uint16_t fat[FS_NUM_BLOQUES];               /* FAT[b] = siguiente bloque */
static uint16_t primer_bloque[MAX_NODOS];          /* inicio de la cadena de cada nodo */
static uint8_t  bloques[FS_NUM_BLOQUES][FS_BLOQUE];
static uint8_t  bloque_sucio[FS_NUM_BLOQUES];      /* bit sucio, como en Mejora 3 */
```

### Escribir un archivo: reservar bloques y encadenarlos

```c
static int escribir_contenido(int i, const char *src, uint32_t len, const char **err_out) {
    if (len > MAX_ARCHIVO - 1u) {
        if (err_out) *err_out = "El archivo pasa de 32 KB";
        return -1;
    }
    int hacen_falta = bloques_para(len);
    if (hacen_falta > fs_bloques_libres() + bloques_de(i)) {
        if (err_out) *err_out = "Disco lleno: no quedan bloques libres";
        return -1;                         /* se revisa ANTES de tocar nada */
    }
    liberar_cadena(i);                     /* los bloques viejos vuelven a estar libres */

    uint32_t k = 0;
    while (k < len && k < FS_EN_NODO) { nodos[i].datos[k] = src[k]; k++; }
    nodos[i].datos[k] = '\0';

    uint16_t anterior = SIN_BLOQUE;
    int b = 0;
    while (k < len) {
        while (b < FS_NUM_BLOQUES && fat[b] != FAT_LIBRE) b++;   /* primer bloque libre */
        if (b >= FS_NUM_BLOQUES) break;
        if (anterior == SIN_BLOQUE) primer_bloque[i] = (uint16_t)b;
        else fat[anterior] = (uint16_t)b;                        /* enlazar */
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
```

### Leer un archivo: seguir la cadena

```c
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
```

Aquí se ve la desventaja de la FAT que mencionó la clase: para llegar al
bloque 5 de un archivo hay que recorrer los 4 anteriores (el inodo de ext4,
con su lista de punteros, llega directo).

### Dónde queda todo en el disco (superbloque v3)

| LBA | Contenido |
|---|---|
| 1 | Superbloque `TIC340FS` (ahora versión 3, con la ubicación de la FAT) |
| 2 a 1036 | Tabla de 128 nodos (igual que en la versión 2) |
| 1040 a 1044 | FAT: `primer_bloque[128]` + `fat[1024]` |
| 1048 a 2071 | Bloques de datos (bloque `b` = LBA 1048 + `b`) |

Al arrancar se lee la FAT y **solo los bloques usados**. Al guardar se
escriben solo los nodos y bloques sucios (la idea del bit D de la Mejora 3).

**Compatibilidad:** un disco de la versión anterior (v2) se carga igual, sin
perder nada. En el primer guardado se escriben la FAT y los bloques y el
superbloque pasa a la versión 3. Esto se probó en QEMU: se creó un disco con
la ISO anterior, se abrió con la nueva, se agrandó un archivo, se guardó y
se reinició.

**Revisión al cargar (como `fsck`):** si el equipo se apagó a mitad de un
guardado, `fs_sanear_nodos()` revisa cada cadena: que termine en `FIN`, que
un bloque no pertenezca a dos archivos y que el largo cuadre con el tamaño.
Lo que esté roto se corta y los bloques que nadie usa se liberan.

### Qué más cambió para aprovecharlo

- **Editor:** hasta 32 KB (`edit`), el contador muestra `/32767 B`.
- **Servidor web:** ya no copia el archivo entero a su búfer; lo lee de
  TIC340FS por partes al enviar cada segmento TCP (`utf8_de_archivo`).
- **Tubería:** nuevo filtro `| agregar <archivo>` (como `>>` en Linux) y
  búferes de 16 KB.
- **Navegador:** "guardar texto" ahora guarda hasta 16 KB.
- `cp`, `find`, `cat`, el portapapeles y el visor del Modo Fácil leen todo
  el archivo (nodo + bloques).

### Cómo probarla

```
ayuda | guardar informe.txt
ayuda | agregar informe.txt         (repetir 3 veces: pasa de 4 KB)
stat informe.txt                    -> Tamaño 7468 / 32767, Bloques: 7
bloques informe.txt                 -> la cadena: 0 -> 1 -> ... -> FIN
bloques                             -> mapa de la FAT y archivos que usan bloques
df                                  -> nodos, bloques libres y dónde está todo en el disco
guardar                             -> "N nodo(s) y M bloque(s) con cambios"
```

Para ver una cadena **no contigua** (bloques salteados):

```
ayuda | guardar a.txt   y   ayuda | agregar a.txt  (2 veces)
ayuda | guardar b.txt   y   ayuda | agregar b.txt  (2 veces)
ayuda | agregar a.txt
bloques a.txt           -> Cadena: 0 -> 1 -> 2 -> 6 -> 7 -> 8 -> 9 -> FIN
```

Los bloques 3, 4 y 5 son de `b.txt`, así que la cadena de `a.txt` los salta.
Ver `capturas/captura_fat_cadena.png`.

---

## Mejora 7: mini base de datos

**Clase:** S19, "Introducción a los sistemas de gestión de bases de datos".

### La idea

En clase: *"Un archivo guarda datos; un SGBD los administra"*. El usuario
(o el programa) dice **qué** quiere y el SGBD decide **cómo** leer y escribir
el disco. En ArgosOS el SGBD es `src/basedatos.c`: guarda cada tabla como un
archivo de texto en la carpeta `/bd` y nadie más lo toca.

```
# Tabla de ArgosOS (Mejora 7). No cambies las 3 primeras líneas.
id:numero|estudiante:texto|materia:texto|nota:numero
siguiente=9
1|Ana Torres|Matematica|9.5
2|Luis Mora|Matematica|7
```

| Concepto de la clase | Cómo se ve en ArgosOS |
|---|---|
| Tabla, fila (registro), columna (campo) | Archivo `/bd/notas.tabla`, una línea por fila, `\|` separa los campos |
| Cada columna tiene un TIPO | `texto` o `numero` (con hasta 2 decimales) |
| Clave primaria (PK) | La columna `id` la pone el SGBD, no se repite ni queda vacía |
| Integridad: rechaza datos inválidos | "Esa columna es numero", columnas de más o de menos, el signo `\|` |
| SQL declarativo | Cada comando muestra su SQL equivalente |
| Atomicidad (todo o nada) | Cada cambio arma la tabla completa y la guarda de una vez |
| `.tables` de sqlite3 | `bd tablas` |

### Los comandos (consola) y su SQL

| Comando de ArgosOS | SQL equivalente |
|---|---|
| `bd crear notas estudiante materia nota:numero` | `CREATE TABLE notas (id INTEGER PRIMARY KEY, estudiante TEXT, materia TEXT, nota REAL);` |
| `bd insertar notas "Rosa Paz" Ciencias 9.25` | `INSERT INTO notas VALUES ('Rosa Paz', 'Ciencias', 9.25);` |
| `bd ver notas` | `SELECT * FROM notas;` |
| `bd buscar notas materia=Lengua y nota>=7 ordenar nota desc` | `SELECT * FROM notas WHERE materia = 'Lengua' AND nota >= 7 ORDER BY nota DESC;` |
| `bd buscar notas estudiante~ana limite 5` | `SELECT * FROM notas WHERE estudiante LIKE '%ana%' LIMIT 5;` |
| `bd cambiar notas 2 nota=7.25` | `UPDATE notas SET nota = 7.25 WHERE id = 2;` |
| `bd borrar notas id=4` | `DELETE FROM notas WHERE id = 4;` |
| `bd resumen notas nota por materia` | `SELECT materia, COUNT(*), AVG(nota) FROM notas GROUP BY materia;` |
| `bd eliminar notas` (solo Administrador) | `DROP TABLE notas;` |
| `bd ejemplo` | crea las tablas `notas` e `inventario` con datos |

Operadores: `=  !=  >  <  >=  <=  ~` (contiene). Un dato con espacios va
entre comillas. También funciona con la tubería:
`bd ver notas | buscar Ana | contar`.

### Modo Fácil (para quien no usa comandos)

**Aplicaciones → 5. Base de Datos.** Lista de tablas (E crea las de ejemplo,
N crea una nueva) y, al abrir una tabla:

- **A** agregar: un formulario pregunta cada columna y valida el tipo.
- **C** cambiar la fila elegida, **D** borrarla (pide confirmación).
- **B** buscar un texto en todas las columnas.
- **O** ordenar (cada O pasa a la siguiente columna, de menor a mayor y
  luego de mayor a menor).
- **R** resumen: cuenta, mínimo, máximo y promedio de cada columna número.

### Código clave

Leer la tabla: el archivo se parte "en el lugar" en celdas (sin copiar):

```c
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
```

Integridad (lo que el SGBD rechaza):

```c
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
```

INSERT con clave primaria automática:

```c
static const char *bd_insertar_fila(char **vals, int n, uint32_t *id_out) {
    if (n != T.ncols - 1) return "Cantidad de datos distinta al número de columnas";
    if (T.nfilas >= BD_MAX_FILAS) return "La tabla llegó al máximo de 500 filas";
    for (int c = 1; c < T.ncols; c++) {
        const char *e = bd_validar(c, vals[c - 1]);
        if (e) return e;                   /* nada se cambia si un dato es inválido */
    }
    int f = T.nfilas;
    char num[12];
    u32_txt(T.siguiente, num);
    const char *e = bd_poner(f, 0, num);   /* id = siguiente (PK) */
    for (int c = 1; !e && c < T.ncols; c++) e = bd_poner(f, c, vals[c - 1]);
    if (e) return e;
    T.nfilas++;
    if (id_out) *id_out = T.siguiente;
    T.siguiente++;
    return 0;
}
```

WHERE: cada condición se evalúa fila por fila (un SGBD real usaría índices):

```c
static int cumple(int f, const cond_t *k) {
    const char *v = T.celda[f][k->col];
    if (k->op == OP_CONT) return b_contiene_ci(v, k->valor);
    int r = comparar(k->col, v, k->valor);   /* numérico si la columna es numero */
    switch (k->op) {
        case OP_IGUAL: return r == 0;
        case OP_DIST:  return r != 0;
        case OP_MAYOR: return r > 0;
        case OP_MENOR: return r < 0;
        case OP_MAYIG: return r >= 0;
        default:       return r <= 0;
    }
}
```

Los números se guardan como enteros x100 (`8.5` → `850`) porque el kernel
no usa la unidad de coma flotante. Así se calculan el promedio y las
comparaciones sin `float`.

### Cómo probarla

```
bd ejemplo
bd ver notas
bd buscar notas materia=Lengua y nota>=7 ordenar nota desc
bd resumen notas nota por materia
bd insertar notas Jose Ciencias abc      -> Error: Esa columna es numero
bd crear asistencia nombre curso edad:numero
bd insertar asistencia "Maria Lopez" 3A 14
cd bd   y   cat notas.tabla              -> el archivo que administra el SGBD
```

Diferencias con un SGBD real (para la defensa): no hay índices ni
transacciones con varios pasos (`BEGIN`/`COMMIT`), ni claves foráneas, y
ArgosOS tiene un solo usuario a la vez, así que no hay bloqueos. Son las
partes que la clase mostró con SQLite.

---

## Mejora 8: servidor web en segundo plano

**Clase:** S13, "Procesos y concurrencia" (y S14 para la planificación).

### El problema

El servidor web del Módulo 11 solo respondía mientras su pantalla estaba
abierta. Al salir de ella la página dejaba de verse en Windows.

### La idea

Que el servidor sea un **proceso en segundo plano**, como `nginx` o un
"demonio" de Linux: tiene su PID, aparece en `ps` y atiende al navegador
mientras el usuario hace otra cosa.

ArgosOS tiene una sola CPU y su planificador no quita la CPU con el reloj,
así que se usa **multitarea cooperativa** (planificación *no apropiativa*,
S14: el proceso suelta la CPU solo). Cada vez que el programa de
primer plano espera (una tecla, un paquete, un tic), pasa por `reloj_hlt()`.
Justo antes de dormir la CPU con `hlt`, se le da un turno al servidor.

```
 shell / editor / Modo Fácil         servidor_web (PID 100)
 -----------------------------       ---------------------------
 espera una tecla                    Bloqueado (espera paquetes)
   -> reloj_hlt()  ----------------> turno: revisar tarjeta de red,
                                     responder al navegador
                   <---------------- vuelve a Bloqueado
   hlt (CPU dormida hasta el tic)
```

Los estados del PCB son los de la clase: se crea en **Nuevo**, pasa a
**Bloqueado** (espera paquetes) y, cuando llega uno, **Bloqueado → Listo →
Ejecución → Bloqueado**. En `ps` aparece con STAT `S` (bloqueado), igual
que un servidor de Linux que espera conexiones.

### Código clave

El "turno" en el tiempo ocioso (`src/reloj.c`):

```c
static void (*tarea_ociosa)(void) = 0;
static int en_tarea_ociosa = 0;

void reloj_set_tarea_ociosa(void (*f)(void)) {
    tarea_ociosa = f;
}

void reloj_hlt(void) {
    if (!irq_encendido) return;
    if (tarea_ociosa && !en_tarea_ociosa) {
        en_tarea_ociosa = 1;          /* no volver a entrar si la tarea espera */
        tarea_ociosa();
        en_tarea_ociosa = 0;
    }
    cpu_en_idle = 1;
    __asm__ volatile("hlt" ::: "memory");
    cpu_en_idle = 0;
}
```

El trabajo del servidor en cada turno (`src/servidor_web.c`):

```c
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
```

**Un solo búfer para dos:** la tarjeta de red tiene un solo búfer de
recepción (`rx_frame`). Si el turno del servidor llegara mientras otro
programa está dentro de `net_poll()`, los dos usarían ese búfer a la vez y
se pisarían (la misma idea de "se pisan" de la Clase 19). Por eso
`net_poll()` lleva la cuenta de si está en uso y el servidor no entra en
ese caso:

```c
static int net_poll_activo = 0;

static void net_poll(void) {
    net_poll_activo++;
    net_poll_real();
    net_poll_activo--;
}

int net_ocupada(void) { return net_poll_activo > 0; }
```

Al encender, el servidor se registra en la tabla de procesos:

```c
slot_pcb = proc_fondo_crear("servidor_web");
if (slot_pcb >= 0) proc_fondo_estado(slot_pcb, PROC_BLOQ);   /* NUEVO -> BLOQUEADO */
reloj_set_tarea_ociosa(tarea_fondo);
```

### Las tablas de la base de datos como página web

Como extra que une las mejoras 7 y 8, el servidor muestra cualquier tabla de
`/bd` como una tabla HTML: `http://localhost:47880/bd/notas.tabla`
(`bd_a_html()` en `basedatos.c`). Ver `capturas/captura_tabla_web.png`.

### Cómo probarla

En la consola:

```
servidor ejemplo          (crea Prueba.html, estilos.css y script.js)
servidor fondo            -> "Servidor web en segundo plano (PID 100)"
ps                        -> aparece servidor_web, estado Bloqueado
```

Ahora, en Windows, abre `http://localhost:47880/Prueba.html` mientras en
ArgosOS sigues escribiendo comandos o editando un archivo. Luego:

```
servidor estado           -> peticiones atendidas y las últimas 5
servidor detener          -> lo apaga
```

En el Modo Fácil: **Internet → 7**, y en esa pantalla la tecla **F** lo deja
en segundo plano. El menú principal muestra "Servidor web: encendido".

---

## Pruebas realizadas (QEMU)

Se probaron en QEMU con un disco IDE, escribiendo con el teclado virtual y
leyendo la pantalla. Para el servidor se usó `curl` y Chrome desde fuera de
la máquina virtual (igual que el navegador de Windows con VirtualBox).

| Prueba | Resultado |
|---|---|
| Archivo de 7 KB: `stat`, `bloques`, `cp`, `rma`, `guardar` y reinicio | El contenido se conserva (mismo conteo con `cat \| contar`) |
| Disco creado con la ISO anterior (v2) abierto con la nueva | Archivos intactos; tras guardar pasa a v3 y reinicia bien |
| Editor con un archivo de 9 KB | Abre, edita y guarda 9005 bytes |
| Servidor entregando un archivo de 16 KB | `Content-Length` correcto y UTF-8 válido |
| `bd ejemplo`, buscar, resumen, cambiar, borrar, crear, insertar | Resultados y SQL correctos; rechaza letras en una columna número |
| Modo Fácil: abrir tabla, ordenar, agregar (con dato inválido), borrar | Funciona; muestra el aviso del dato inválido |
| `servidor fondo` + `curl` con la consola en espera y con el editor abierto | Responde 200 en ambos casos |
| `servidor detener` + `curl` | Sin respuesta, como debe ser |
| Tabla `/bd/notas.tabla` en Chrome | Se ve como tabla HTML; tras `bd insertar` aparece la fila nueva |

No se probó en la VirtualBox de Jack. La regla de reenvío del puerto 47880
es la misma del Módulo 11.

## Límites (por si preguntan)

- 32 KB por archivo y 512 KB de bloques en total (todo TIC340FS vive en RAM).
- Hasta 500 filas y 7 columnas por tabla; 31 caracteres por dato.
- El servidor atiende cuando el programa de primer plano espera. Si un
  programa usa la CPU sin parar (sin esperar teclas ni tics), el servidor
  espera a que termine: es la limitación de la planificación no apropiativa
  frente a la apropiativa (S14).
- El servidor no se enciende solo al arrancar: se enciende con `servidor fondo`
  o con la tecla F.
