.set ALIGN,    1<<0
.set MEMINFO,  1<<1
.set FLAGS,    ALIGN | MEMINFO
.set MAGIC,    0x1BADB002
.set CHECKSUM, -(MAGIC + FLAGS)

.section .multiboot
.align 4
.long MAGIC
.long FLAGS
.long CHECKSUM

# Depuración: pila del kernel de 32 KB (antes 16 KB).
# Medido con gcc -fstack-usage: la cadena más profunda (menú -> Google
# Académico -> HTTP -> TCP -> red) usa unos 9 KB, más lo que apilan las
# interrupciones. Con 16 KB quedaba poco margen y un desbordamiento de
# pila no avisa: pisa en silencio las variables que están debajo.
.section .bss
.align 16
stack_bottom:
.skip 32768
stack_top:

.section .text
.global _start
.type _start, @function
_start:
    mov $stack_top, %esp
    push %ebx                 # direccion de la estructura multiboot (RAM detectada)
    push %eax                 # numero magico de GRUB
    call kernel_main
    cli
1:  hlt
    jmp 1b

.section .note.GNU-stack,"",@progbits
