/* missing.s — (Ed9 V1) stand-ins for Windows functions Crimson doesn't
   have yet. Each unknown import is pointed at its own small stub here
   (they're code, so read-only and runnable like the rest of winrun), which
   says which one it is; only if the program actually calls it does
   win_missing() name the function and end the program. */
.section .text
.global win_missing_stubs
.global win_missing_stub_count
.balign 16
win_missing_stubs:
.set i, 0
.rept 256
    mov $i, %eax            /* which one (5 bytes) */
    jmp missing_common      /* (5 bytes) */
    .balign 16
.set i, i + 1
.endr

missing_common:
    and $-16, %rsp          /* C wants a 16-byte aligned stack */
    mov %eax, %edi          /* win_missing(index): never returns */
    call win_missing
    ud2

.section .rodata
.balign 4
win_missing_stub_count:
    .long 256
