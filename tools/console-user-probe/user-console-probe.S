// 最小用户程序：真实打开控制台并建立stdout，再执行write；不退出PID1。
// 失败时通过同一write入口的明确参数记录上一步errno，保留内核真实返回。
.section __TEXT,__text,regular,pure_instructions
.p2align 2
.globl _start
_start:
    adrp x0, console_path@PAGE
    add x0, x0, console_path@PAGEOFF
    mov x1, #1
    mov x2, #0
    mov x16, #5
    svc #0x80
    b.cs open_failed
    mov x19, x0
    mov x1, #1
    mov x16, #90
    svc #0x80
    b.cs dup_failed
    mov x0, #1
    adrp x1, message@PAGE
    add x1, x1, message@PAGEOFF
    mov x2, #6
    b do_write
open_failed:
    mov x1, x0
    mov x0, #-1
    mov x2, #0
    b do_write
dup_failed:
    mov x1, x0
    mov x0, #-2
    mov x2, #0
do_write:
    mov x16, #4
    svc #0x80
stay_alive:
    b stay_alive
.section __TEXT,__const
console_path:
    .asciz "/dev/console"
message:
    .ascii "M15OK\n"
