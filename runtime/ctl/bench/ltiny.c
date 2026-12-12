/* ltiny: the smallest Linux x86_64 program: exit_group(0). Built with -static -nostdlib. */
void _start(void) { __asm__ volatile("mov $231, %eax\n xor %edi, %edi\n syscall"); for (;;) ; }
