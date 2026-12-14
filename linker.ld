ENTRY(_start)
SECTIONS
{
    . = 1M;
    _kernel_start = .;
    .text BLOCK(4K) : ALIGN(4K) { *(.multiboot) *(.text*) }
    .rodata BLOCK(4K) : ALIGN(4K) { *(.rodata*) }
    .data BLOCK(4K) : ALIGN(4K) { *(.data*) }
    .bss BLOCK(4K) : ALIGN(4K) { *(COMMON) *(.bss*) }
    _kernel_end = .;
}

/* Depuración: paginacion_init() solo mapea los primeros 4 MB (mapeo
 * identidad). Si el kernel crece más allá, fallaría al arrancar con un
 * fallo de página difícil de entender. Mejor que falle al compilar. */
ASSERT(_kernel_end <= 0x400000, "El kernel supera los 4 MB mapeados por paginacion_init() (mem.c)")
