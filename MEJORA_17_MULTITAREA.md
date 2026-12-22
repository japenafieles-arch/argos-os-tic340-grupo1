# Mejora 17: multitarea real con Round Robin (22 de diciembre de 2026)

ArgosOS ahora reparte la CPU entre varios programas a la vez. El **reloj** le
quita la CPU al que ya gastó su turno, aunque no quiera soltarla. En la Clase 14
eso se llama planificación **apropiativa** (*preemptive*).

Esta versión está en la rama `multitarea-round-robin` y **ya incluye las mejoras
14, 15 y 16** (512 archivos, deshacer en el editor y subir archivos desde Windows).

| Tema de clase | Dónde está en ArgosOS |
|---|---|
| S13: PCB, estados y cambio de contexto | `planificar()`, `ctx_switch`, `ps` |
| S14: cola de listos, quantum y Round Robin | `multitarea_tic()`, comando `quantum` |
| S11: interrupción del reloj (IRQ0) | final de `irq_manejador()` |
| S17: sección crítica y semáforos | `SECCION_CRITICA`, `sem_esperar()` |

---

## 1. El problema

El servidor web y las descargas ya aparecían en `ps`, pero solo avanzaban
cuando el programa en pantalla **esperaba** algo. Si ese programa se ponía a
calcular, todo lo demás se detenía. Eso es planificación **no apropiativa**.

Se midió pidiendo una página al servidor web mientras la consola calculaba
durante unos 10 segundos:

| Versión | Lo que tardó la página |
|---|---|
| Anterior | **9,45 segundos** (esperó a que terminara el cálculo) |
| Con Round Robin | **0,02 a 0,04 segundos** |

## 2. La idea

Cada proceso tiene su propia **pila** y su **PCB**. El reloj interrumpe 100 veces
por segundo (un *tic* cada 10 ms) y el turno, o **quantum**, dura 2 tics:

```
 Proceso A calculando...
        |
        v   IRQ0 (cada 10 ms)
 1. cpu.s guarda los registros de A en la pila de A
 2. ¿A ya gastó su quantum?   No: A sigue
        | Sí
        v
 3. A pasa de Ejecución a Listo y va al final de la cola
 4. Se saca al primero de la cola de listos: B
 5. ctx_switch: guarda el ESP de A en su PCB y carga el ESP de B
 6. iret: la CPU sigue en B, justo donde B se había quedado
```

Los estados son los de la Clase 13:

```
             le toca la CPU
  NUEVO -> LISTO ----------> EJECUCIÓN -> TERMINADO
             ^  <----------      |
             |  fin del quantum  | espera el reloj, una tecla,
             |                   v un semáforo o el disco
             +------------- BLOQUEADO
```

Si nadie está listo, corre `kernel/idle` (PID 0), que ejecuta `hlt` para que la
CPU descanse.

---

## 3. El código

### 3.1 El reloj llama al planificador (`src/reloj.c`)

Al final de `irq_manejador()`. Va **después del EOI** porque el proceso
interrumpido puede tardar varios turnos en volver a esta línea. Si el PIC
siguiera esperando el EOI, no llegarían más tics.

```c
    if (vec >= 40) outb(PIC2_CMD, PIC_EOI);
    outb(PIC1_CMD, PIC_EOI);

    if (vec == 32) multitarea_tic();
    else if (vec == 33) multitarea_tecla();
```

### 3.2 Round Robin (`src/multitarea.c`)

```c
void multitarea_tic(void) {
    if (!activa) return;
    contabilizar();
    linea[linea_pos] = (uint8_t)actual;
    linea_pos = (linea_pos + 1) % LINEA_N;

    /* 1) Despertar a los que ya cumplieron su tiempo. Entran a la cola ANTES
     *    que el expulsado, como en el ejemplo de la Clase 14. */
    uint32_t ahora = reloj_ticks();
    for (int i = 0; i < MAX_PROCS; i++)
        if (hilos[i].espera == E_DURMIENDO && (int32_t)(ahora - hilos[i].despertar) >= 0)
            multitarea_despertar(i);

    if (actual == PROC_SLOT_IDLE) { salir_de_ocioso(); return; }

    /* 2) ¿Se acabó el quantum? */
    if (--quantum_resta > 0) return;
    quantum_resta = quantum;
    if (cola_n == 0) return;                       /* está solo: sigue él */
    proc_pcb(actual)->estado = PROC_LISTO;         /* EJECUCIÓN -> LISTO */
    cola_poner(actual);                            /* al final de la cola */
    total_expulsados++;
    planificar();
}
```

### 3.3 El planificador y el cambio de contexto

`planificar()` decide quién sigue. `ctx_switch` (en `cpu.s`, ya existía para
`proc demo`) lo pone en la CPU.

```c
static void planificar(void) {
    int viejo = actual;
    int nuevo = cola_sacar();
    if (nuevo < 0) nuevo = PROC_SLOT_IDLE;         /* nadie listo: descansar */

    contabilizar();
    quantum_resta = quantum;
    pcb_t *pn = proc_pcb(nuevo);
    pn->estado = PROC_EJEC;                        /* LISTO -> EJECUCIÓN */
    if (nuevo == viejo) return;

    revisar_pila(viejo);
    pn->cambios_ctx++;
    total_cambios++;
    actual = nuevo;
    ctx_switch(&proc_pcb(viejo)->esp, pn->esp);
    /* Aquí se sigue cuando a "viejo" le vuelva a tocar la CPU */
}
```

```asm
ctx_switch:
    push %ebp               # guardar los registros del proceso viejo
    push %ebx
    push %esi
    push %edi
    mov 20(%esp), %eax
    mov %esp, (%eax)        # ESP viejo -> su PCB
    mov 24(%esp), %esp      # ESP del nuevo: desde aquí se usa OTRA pila
    pop %edi
    pop %esi
    pop %ebx
    pop %ebp
    ret                     # vuelve a donde se quedó el proceso nuevo
```

### 3.4 Crear un proceso

Un proceso nuevo todavía no se ha "quedado" en ninguna parte. Por eso se le
prepara la pila **como si ya hubiera pasado** por `ctx_switch`:

```c
    uint32_t *sp = p + n;
    *--sp = 0;                                     /* hilo_inicio no regresa */
    *--sp = (uint32_t)hilo_inicio;                 /* aquí "vuelve" el ret */
    *--sp = 0;                                     /* ebp */
    *--sp = 0;                                     /* ebx */
    *--sp = 0;                                     /* esi */
    *--sp = 0;                                     /* edi */
```

El servidor web es ahora un proceso que se escribe de corrido (`src/servidor_web.c`):

```c
static void proceso_servidor(void) {
    while (servidor_activo) {
        atender();
        multitarea_dormir(1);
    }
}

    slot_pcb = multitarea_crear("servidor_web", proceso_servidor, pila_servidor, sizeof(pila_servidor));
```

### 3.5 Bloquearse de verdad en un semáforo (`src/semaforo.c`)

El proceso de descargas espera en `llenos`. Mientras no hay pedidos está
Bloqueado y gasta 0 % de CPU:

```c
void sem_esperar(semaforo_t *s, int slot) {
    uint32_t f = irq_apagar();
    if (!sem_wait(s, slot))
        while (sem_esperando(s, slot)) multitarea_bloquear();
    irq_restaurar(f);
}
```

Las interrupciones se apagan un momento para que el reloj no pueda entrar entre
"el semáforo está en 0" y "me bloqueo", porque ahí se perdería el aviso.

### 3.6 Proteger el disco, los archivos y la red

Con turnos aparece un peligro nuevo: el reloj puede interrumpir a un proceso **a
la mitad de escribir la FAT**, y otro puede empezar a escribir también. El
disco quedaría dañado. Se llama **condición de carrera**.

> Este tema (carrera y mutex) es de la Clase 16. Si preguntan, basta con la
> idea de la Clase 17: es un semáforo que empieza en 1, así que solo entra uno.

La solución es un único candado para disco, archivos y red. Se pone al inicio
de cada función que los usa:

```c
#define SECCION_CRITICA \
    int _sc __attribute__((cleanup(nucleo_salir_auto), unused)) = nucleo_entrar()

static void atender(void) {
    SECCION_CRITICA;                  /* red y archivos: uno a la vez */
    ...
}                                     /* al salir de la función se libera sola */
```

```c
static void nucleo_tomar(void) {                   /* con interrupciones apagadas */
    if (nuc_dueno < 0) { nuc_dueno = actual; return; }
    nuc_cola[nuc_n++] = actual;                    /* ocupado: a la cola */
    total_esperas_nucleo++;
    soltar_cpu(E_ESPERA_NUCLEO);                   /* Bloqueado, sin gastar CPU */
}
```

Es **uno solo**, y no uno para el disco y otro para la red, para que dos procesos
nunca puedan quedarse esperando el uno al otro (interbloqueo).

---

## 4. Cómo mostrarlo en la defensa

**Demostración 1: el Round Robin en vivo (1 minuto)**

1. En la consola escribe `multitarea`.
2. Pulsa **N** tres veces. Aparecen `calculo_A`, `calculo_B` y `calculo_C`, que
   calculan primos y nunca sueltan la CPU por su cuenta.
3. Cada uno recibe 33 % y la línea de tiempo muestra `AABBCCAABBCC`. Es un
   diagrama de Gantt con los turnos **reales**, no una simulación.
4. Pulsa **+** varias veces para subir el quantum: los bloques se alargan.
5. Pulsa **X** para terminar procesos y **ESC** para volver.

![Tres procesos con quantum de 20 ms](capturas/r3_tres_procesos_20ms.png)

![Los mismos con quantum de 100 ms](capturas/r4_quantum_100ms.png)

**Demostración 2: el servidor web responde mientras la consola calcula**

1. Escribe `servidor fondo` y abre `http://localhost:47880/` en Windows.
2. Escribe `multitarea prueba`. La consola calcula primos durante 10 segundos.
3. Mientras tanto, recarga la página varias veces: responde al instante.

![Prueba y estado](capturas/r1_prueba_y_estado.png)

| Comando | Qué hace |
|---|---|
| `multitarea` | Pantalla en vivo (también con **M** en el Monitor) |
| `multitarea estado` | Tics, turnos y pila usada de cada proceso |
| `multitarea prueba` | Calcula 10 s sin soltar la CPU (Esc corta) |
| `quantum` / `quantum 50` | Ver o cambiar el turno, de 10 a 500 ms |
| `ps` | Tabla de PCB con el ESP y los tics reales |

**Preguntas que pueden hacer**

- *¿Qué pasa si el quantum es muy grande?* Se parece a FCFS: cada uno espera
  mucho su turno. *¿Y si es muy pequeño?* Se gasta más tiempo en cambios de contexto.
- *¿Dónde se guarda el contexto?* Los registros, en la pila del proceso. El ESP,
  que dice dónde está esa pila, en su PCB.
- *¿Son procesos o hilos?* Tienen PCB, PID, pila y estados propios, pero
  comparten la memoria del núcleo (el mismo CR3). En rigor son **hilos del núcleo**.

---

## 5. Qué se probó

Todo en QEMU:

| Prueba | Resultado |
|---|---|
| Tres procesos de cálculo a la vez | 33 % de CPU cada uno |
| Consola escribiendo archivos, 25 subidas y 7195 páginas pedidas a la vez | 0 fallos; 0 archivos dañados al reiniciar |
| Lo mismo con el reloj a 1000 Hz y cálculos permanentes | 10 806 páginas, 0 fallos, 0 archivos dañados |
| Dos procesos escribiendo a la vez **con** el candado (*) | 0 archivos dañados de 2478 |
| La misma prueba **sin** el candado (*) | 48 853 dañados de 48 897 |
| Puntero nulo o pila desbordada en un proceso de fondo | El sistema se detiene y antes guarda los archivos |
| Disco creado con la versión de 128 archivos | Se lee y se puede seguir usando |
| Subir un archivo con el editor abierto | Llega completo y el editor no pierde nada |
| Descargas, base de datos, juegos, recordatorios, monitor y video de demostración | Funcionan |

(*) En una compilación especial, con una pausa dentro del reparto de bloques
para provocar el choque. Se hizo antes de unir las mejoras 14 a 16; el candado
es el mismo.

Al revisar el código se corrigieron además dos errores que ya existían: un
doble `wait` en el mutex de descargas y que ver una tabla por la web podía
cambiar la tabla que el usuario tenía abierta en `bd`.

**Sin probar:** VirtualBox y Windows reales, y YouTube con Internet real.

## 6. Límites

- Hay un solo candado. Mientras un proceso escribe en el disco o usa la red, los
  demás pueden calcular, pero para el disco o la red esperan su turno.
- La pantalla y el teclado son de la consola. Los procesos de fondo no abren
  ventanas.
- Los procesos de cálculo son parte del núcleo. No se cargan programas desde un archivo.
- En `ps`, `init/argos`, `reloj_irq0` y `tic340fs` son partes del núcleo que se
  muestran como referencia. No entran en la cola de listos.
- **Usa siempre una ISO de 512 archivos** (esta o la de las mejoras 14 a 16)
  con este disco. Una ISO más antigua puede cortar archivos si ya hay más de 128.

## 7. Archivos cambiados

| Archivo | Cambio |
|---|---|
| `multitarea.c`, `multitarea.h` | Nuevos: planificador, candado, comandos y pantalla |
| `reloj.c` | La IRQ0 llama al planificador; ya no hay "tareas ociosas" |
| `proc.c`, `proc.h` | Hasta 20 procesos, con tics y turnos reales |
| `semaforo.c` | Operaciones sin interrupción y bloqueo real |
| `servidor_web.c`, `descargas.c` | Ahora son procesos con su propia pila |
| `fs.c`, `net.c`, `audit.c`, `scholar.c`, `basedatos.c` | `SECCION_CRITICA` en las funciones públicas |
| `mem.c`, `kernel.c`, `monitor.c`, `Makefile` | Parada segura, comandos y tecla M |
