/* crt0.s — where every program starts. MyOS jumps here in user mode with
   argc in rdi and argv in rsi, and the stack 16-byte aligned; main()'s
   return value becomes the exit code. */
.section .text.start
.global _start
_start:
    call __crimson_start    /* (Ed7 V10) a fresh stack canary first */
    call main
    mov %eax, %edi          /* exit(main's result) */
    xor %eax, %eax          /* system call 0: exit */
    int $0x80
    ud2                     /* never reached */
