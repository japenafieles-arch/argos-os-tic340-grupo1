# ARGOS - Sistema Operativo

Sistema operativo de consola para x86 (32 bits), arrancado con GRUB (multiboot).

**¿Quieres instalarlo?** Sigue la [Guía práctica de implementación](GUIA_DE_IMPLEMENTACION.md).
La ISO y el instalador para Windows están en [`descargas/`](descargas/).

## Estructura

```
ArgosOS/
├── Makefile          Compila el kernel y la ISO
├── linker.ld         Mapa de memoria del kernel (carga en 1 MB)
├── boot/grub/        Configuración de GRUB para la ISO
├── src/              Código fuente del kernel
│   ├── boot.s        Punto de entrada (_start) y cabecera multiboot
│   ├── cpu.s         GDT, IDT, excepciones, IRQ y cambio de contexto
│   ├── kernel.c      Arranque, usuarios y shell de comandos
│   ├── ui.c          Menú Fácil (cuadrícula de íconos) y explorador de archivos
│   ├── fs.c          Sistema de archivos TIC340FS
│   ├── deshacer.c    Deshacer y rehacer del editor (Mejora 15)
│   ├── tuberia.c     Tubería | de la consola (Mejora 5)
│   ├── recordatorio.c Recordatorios en segundo plano (Mejora 4)
│   ├── ata.c         Driver de disco ATA
│   ├── mem.c         Gestión de memoria
│   ├── proc.c        Procesos (PCB) y simulador de planificación
│   ├── multitarea.c  Multitarea real: Round Robin con la IRQ0 (Mejora 17)
│   ├── teclado.c     Driver de teclado
│   ├── reloj.c       Reloj y zona horaria
│   ├── audit.c       Registro de auditoría
│   ├── pci.c         Bus PCI
│   ├── e1000.c       Driver de red Intel e1000
│   ├── net.c         Pila de red (ARP, IP, TCP, DNS, HTTP)
│   ├── scholar.c     Búsqueda académica vía pasarela
│   ├── youtube.c     Reproductor de YouTube en VGA vía pasarela
│   ├── navegador.c   Navegador web de texto y lector de PDF (Módulo 10)
│   ├── servidor_web.c Servidor web: páginas de TIC340FS a Windows (Módulo 11)
│   ├── monitor.c     Monitor del sistema
│   ├── apps.c        Aplicaciones
│   └── juegos.c      Juegos
├── nube/             Pasarela Python (Fly.io) usada por scholar y YouTube
└── historial/        Scripts .sh antiguos (v2 ... colegios) y pasarelas previas.
                      primer_avance_v8_3/ es la entrega de noviembre
```

## Requisitos (Ubuntu o WSL)

```
sudo apt install -y build-essential gcc-multilib grub-pc-bin grub-common xorriso mtools
```

Para probar en QEMU: `sudo apt install -y qemu-system-x86`

## Compilar

```
make                 # kernel + ISO  ->  build/argos_os.iso
make kernel          # solo el kernel ->  build/kernel.elf
make run             # arranca la ISO en QEMU
make windows         # (WSL) copia la ISO y la pasarela a C:\Users\Public
make clean           # borra la carpeta build/
```

Con la pasarela en la nube (equivale a `bash argos_os_colegios.sh HOST PUERTO`):

```
make clean
make SCHOLAR_HOST=argos-scholar-tuusuario.fly.dev            # puerto 80
make SCHOLAR_HOST=mi-servidor.com SCHOLAR_PORT=8080
```

Haz `make clean` al cambiar de host para que `scholar.c` se vuelva a compilar.

## Conexión a Internet (Google Académico y YouTube)

ARGOS no tiene HTTPS, así que entra a Google Académico y YouTube a través de
una **pasarela** (`nube/argos_scholar_gateway.py`) que traduce HTTP a HTTPS.
Sin la pasarela encendida, *Verificar conexión* muestra "Sin respuesta".

**Opción recomendada – instalador de un clic (`make paquete`):** genera
`build/ArgosOS_Windows.zip`. En cualquier PC con Windows se descomprime y se da
doble clic a `Instalar_ArgosOS.bat`: instala Python si falta, deja la pasarela
encendiéndose sola y oculta al iniciar Windows, crea la máquina virtual
"ArgosOS" (NAT + Intel PRO/1000 + disco de 64 MB) y la abre. Una máquina virtual
no puede instalar programas en el PC (está aislada por seguridad), por eso
hace falta este paso una vez por computadora.

**Opción A – pasarela en tu PC a mano (modo `auto`, por defecto):**

1. `make windows` (copia la ISO y la carpeta `argos_nube` a `C:\Users\Public`).
2. En Windows, doble clic en `C:\Users\Public\argos_nube\iniciar_pasarela.bat`
   y dejar la ventana abierta (necesita Python 3).
3. La VM debe tener la red en **NAT** con adaptador **Intel PRO/1000**: así ARGOS
   ve al PC como `10.0.2.2`. La pasarela usa el puerto 47810 (o 47811/47812 si está
   ocupado; el 8080 se evitó porque otros programas lo usan) y ArgosOS la busca sola.

**Opción B – pasarela en la nube (Oracle Cloud, recomendada):** seguir
`nube/oracle/GUIA_ORACLE.md` y compilar con `make SCHOLAR_HOST=IP_DEL_SERVIDOR`.
La ISO queda lista para usar sin nada más; si la nube no responde, prueba sola
la pasarela del PC. (También sirve Fly.io con `fly deploy` desde `nube/`.)

Internet → *6. Verificar conexión* revisa paso a paso tarjeta, IP (DHCP), DNS y
pasarela, y dice qué hacer. La pasarela elegida se guarda en `pasarela.cfg`
(escribe `auto` para volver a la del PC).

## Video de YouTube fluido

- La pasarela baja el video con yt-dlp, ffmpeg lo reduce a 64x36 píxeles y
  15 cuadros/s, y lo manda a ARGOS en tramos de 30 cuadros (2 s) con su paleta
  de 16 colores (los colores parecidos se reusan entre tramos para que no salten).
- ARGOS usa doble búfer: mientras muestra un tramo, baja el siguiente en segundo
  plano (`net_http_async_*` en net.c) y el reloj del video (PIT a 100 Hz) marca
  cada cuadro. Antes se detenía a descargar cada 2 s y se veía como un GIF.
- Si la pasarela no puede bajar el video real (falta yt-dlp/deno o YouTube lo
  bloquea), muestra una "VISTA PREVIA" (imágenes sueltas) y ARGOS dice el motivo
  debajo del video. La pasarela actualiza yt-dlp sola una vez al día.

## Navegador web de texto y lector de PDF (Módulo 10)

- Internet → *2. Navegador Web en Texto* o el comando `web <búsqueda>`
  (`web ir es.wikipedia.org/wiki/Linux` abre una dirección).
- La pasarela busca (DuckDuckGo, Bing o Wikipedia), descarga la página y la
  convierte en texto de 78 columnas por pantallas de 20 líneas
  (`/web/search`, `/web/read`). Los enlaces aparecen como `[n]`.
- Teclas: AvPág/RePág, L (abrir enlace n), B (volver), D (ir a dirección),
  G (guardar el texto en un archivo de hasta 16 KB), ESC.
- En Google Académico, la tecla **P** baja el PDF del artículo (enlace [PDF]
  de Scholar, OpenAlex, Crossref o `citation_pdf_url` de la página) y lo lee
  con el mismo lector. La pasarela usa `pypdf` para sacar el texto.
- Páginas con captcha: ArgosOS no intenta resolverlos (están hechos para que
  los resuelva una persona). La pasarela reconoce el captcha (códigos 403/429/503
  o marcas como `g-recaptcha`, `cf-chl`, "Just a moment...") y busca otro camino:
  - Wikipedia se lee siempre por su API oficial (`api.php?action=parse`).
  - Si el PDF de la editorial pide captcha, busca el mismo artículo (por DOI o
    título) en arXiv, OpenAlex y Semantic Scholar y abre la copia libre.
  - Otras páginas: muestra la copia guardada en Internet Archive.
  - Si nada sirve, muestra un mensaje que explica qué pasó y qué hacer.

## Servidor web: ver en Windows las páginas guardadas en ArgosOS (Módulo 11)

- ArgosOS escucha en su puerto 80 y entrega los archivos de TIC340FS
  (`.html`, `.css`, `.js`, `.svg`, `.txt`). VirtualBox reenvía el puerto
  47880 de Windows al 80 de ArgosOS (el instalador crea la regla `argos-web`;
  `Activar_servidor_web.bat` la pone en tus otras máquinas).
- Internet → *7. Servidor Web* o el comando `servidor`
  (`servidor ejemplo` crea `Prueba.html`, `estilos.css` y `script.js`).
- Tecla F (o `servidor fondo`): el servidor sigue atendiendo en segundo plano
  mientras usas ArgosOS (Mejora 8). `servidor estado` y `ps` lo muestran;
  `servidor detener` lo apaga.
- En Windows: `http://localhost:47880/Prueba.html` (lista de archivos:
  `http://localhost:47880/`). Tecla E: editar, luego F5 en el navegador.
- **Subir archivos de Windows a ArgosOS:** `http://localhost:47880/subir`
  (Mejora 16, archivos de texto).
- Cada archivo puede tener hasta 32 KB (Mejora 6).
- Explicación completa con el código: [SERVIDOR_WEB.md](SERVIDOR_WEB.md).

## Mejoras basadas en las clases (diciembre 2026)

Cada mejora está en su propio commit (`git log`) y el código lleva
comentarios "Mejora N" para ubicarla.

| Mejora | Clase | Archivos | Cómo probarla |
|---|---|---|---|
| 1. Teclado por interrupción IRQ1 con cola circular | 11 (E/S e interrupciones) | teclado.c, reloj.c | `kbd irq` |
| 2. Esc como señal para cortar comandos largos | 17 (señales) | teclado.c, kernel.c, net.c, monitor.c | `sleep 20` y pulsar Esc |
| 3. Guardado con bit sucio y autoguardado | 10 (bit D), 12 (archivos) | fs.c | `guardar`, `autoguardado` |
| 4. Recordatorios en segundo plano con la IRQ0 | 13 y 14 (procesos, timer) | recordatorio.c, proc.c, reloj.c | `recordar 30s Hola` y `ps` |
| 5. Tubería `\|` en la consola | 17 (pipes) | tuberia.c, kernel.c | `ls \| buscar txt \| contar` |
| 6. Archivos de hasta 32 KB con bloques encadenados (FAT) | 12 (archivos: FAT vs inodo) | fs.c, fs.h, servidor_web.c, tuberia.c | `ayuda \| agregar a.txt` (varias veces), `stat a.txt`, `bloques a.txt` |
| 7. Mini base de datos (tablas, `crear`, `insertar`, `buscar`...) | 19 (SGBD, tablas, SQL) | basedatos.c, fs.c, apps.c, kernel.c | `bd ejemplo`, `bd buscar notas nota>7 ordenar nota desc`; Modo Fácil: Aplicaciones → 5 |
| 8. Servidor web en segundo plano (proceso de fondo) | 13 (procesos, estados, PCB) | servidor_web.c, reloj.c, net.c, proc.c, ui.c | `servidor fondo`, `ps`, `servidor estado`, `servidor detener`; en la pantalla del servidor, tecla F |
| 14. 512 archivos y carpetas (antes 128) | 12 (superbloque, nodos), 9 (páginas) | fs.c, fs.h, mem.c, linker.ld | `df`, `mem` |
| 15. Deshacer, buscar y reemplazar en el editor | 5 (pila) | deshacer.c, fs.c, teclado.c | `edit carta.txt` y Ctrl+Z, Ctrl+Y, Ctrl+F, F3, Ctrl+R |
| 16. Subir archivos desde Windows | 11 (E/S), 12 (archivos) | servidor_web.c, recordatorio.c | `servidor fondo` y abrir `http://localhost:47880/subir` |
| 17. Multitarea real con Round Robin | 13 (PCB, estados), 14 (quantum), 17 (semáforos) | multitarea.c, reloj.c, semaforo.c, servidor_web.c, descargas.c | `multitarea` y la tecla N; `multitarea prueba` con el servidor encendido |

Las mejoras 9 a 13 están en [MEJORAS_9_13.md](MEJORAS_9_13.md) y las 14 a 16
en [MEJORAS_14_16.md](MEJORAS_14_16.md). La 17 está en
[MEJORA_17_MULTITAREA.md](MEJORA_17_MULTITAREA.md).

Las mejoras 6, 7 y 8 (archivos de 32 KB, base de datos y servidor en segundo
plano) se explican con su código en [MEJORAS_FINALES.md](MEJORAS_FINALES.md);
las capturas están en `capturas/`.

## Modo Fácil con íconos (14 dic 2026)

El menú principal del Modo Fácil es ahora una cuadrícula de 3 x 3 íconos
dibujados con caracteres de bloque VGA (sin modo gráfico), con el nombre debajo
de cada uno. Se elige con las flechas y Enter; las teclas 1-9 siguen sirviendo
de atajo. Explicación con el código en [MODO_FACIL_ICONOS.md](MODO_FACIL_ICONOS.md).

## Depuración antes de la entrega (14 dic 2026)

Nueve arreglos (un commit por arreglo). Explicación con el código de cada
uno en [DEPURACION.md](DEPURACION.md). Los más importantes:

- Ya no se pueden perder todos los archivos al descartar un archivo nuevo.
- Si el disco queda dañado (apagado a mitad de un guardado), los archivos
  se recuperan en vez de empezar con el disco vacío.
- Guardado al cerrar sesión y guardado de emergencia si el sistema se detiene.

## Historial

Antes el código vivía dentro de scripts `.sh` que generaban todos los archivos.
Esos scripts están en `historial/` sin cambios. El primer avance que se
subió a este repositorio (v8.3) está en `historial/primer_avance_v8_3/`. A partir de ahora la fuente
es `src/` y los cambios se registran con git (`git log`).
