// 正常编号以原生write_nocancel397写入日志；最终或错误用write4触发已验证的553返回。
// select93 的64位 timeval 来自相同XNU版本；所有返回必须真实成功才继续计数。
.section __TEXT,__text,regular,pure_instructions
.p2align 2
.globl _start
_start:
    // Mach-O原始入口参数栈可能只按8字节对齐，先保留原指针再建立工作栈。
    mov x23, sp
    and x9, x23, #0xfffffffffffffff0
    mov sp, x9
    sub sp, sp, #64
    adrp x0, console_path@PAGE
    add x0, x0, console_path@PAGEOFF
    mov x1, #1
    mov x2, #0
    mov x16, #5
    svc #0x80
    b.cs fail_open
    mov x19, x0
    mov x1, #1
    mov x16, #90
    svc #0x80
    b.cs fail_dup
    cmp x0, #1
    b.ne fail_dup
    mov x16, #20
    svc #0x80
    b.cs fail_pid
    cmp x0, #1
    b.ne fail_pid
    // Mach trap89返回真实timebase，原生syscall116第三参数返回单调时钟。
    str xzr, [sp, #32]
    add x0, sp, #32
    mov x16, #-89
    svc #0x80
    cmp x0, #0
    b.ne fail_time
    ldr w25, [sp, #32]
    ldr w26, [sp, #36]
    mov x0, x25
    cbz x25, fail_time
    mov x0, x26
    cbz x26, fail_time
    mov x0, #0
    mov x1, #0
    add x2, sp, #40
    mov x16, #116
    svc #0x80
    b.cs fail_time
    cmp x0, #0
    b.ne fail_time
    ldr x24, [sp, #40]
    adrp x8, live_message@PAGE
    add x8, x8, live_message@PAGEOFF
    ldr x9, [x8]
    str x9, [sp]
    ldr w9, [x8, #8]
    str w9, [sp, #8]
    mov x20, #0
loop_live:
    mov x8, #10
    udiv x9, x20, x8
    msub x10, x9, x8, x20
    add w9, w9, #48
    add w10, w10, #48
    strb w9, [sp, #8]
    strb w10, [sp, #9]
    mov x0, #1
    mov x1, sp
    mov x2, #11
    mov x16, #397
    svc #0x80
    b.cs fail_write
    cmp x0, #11
    b.ne fail_write
    cmp x20, #60
    b.eq complete
    // 每次重新设置超时；内核允许修改用户结构，不能复用消耗后的值。
    mov x8, #1
    str x8, [sp, #16]
    str xzr, [sp, #24]
    mov x0, #0
    mov x1, #0
    mov x2, #0
    mov x3, #0
    add x4, sp, #16
    mov x16, #93
    svc #0x80
    b.cs fail_select
    cmp x0, #0
    b.ne fail_select
    add x20, x20, #1
    b loop_live
complete:
    mov x0, #0
    mov x1, #0
    add x2, sp, #40
    mov x16, #116
    svc #0x80
    b.cs fail_time
    cmp x0, #0
    b.ne fail_time
    ldr x0, [sp, #40]
    subs x27, x0, x24
    b.lo fail_time
    // 乘法溢出必须明确失败，不能截断成看似有效的持续时间。
    mov x0, x27
    umulh x8, x27, x25
    cbnz x8, fail_time
    mul x27, x27, x25
    udiv x27, x27, x26
    adrp x8, complete_message@PAGE
    add x8, x8, complete_message@PAGEOFF
    mov x9, sp
    mov x10, #34
copy_complete:
    ldrb w11, [x8], #1
    strb w11, [x9], #1
    subs x10, x10, #1
    b.ne copy_complete
    mov x8, x27
    add x9, sp, #32
    mov x10, #16
    adrp x12, hex_digits@PAGE
    add x12, x12, hex_digits@PAGEOFF
format_duration:
    and x11, x8, #15
    ldrb w11, [x12, x11]
    strb w11, [x9], #-1
    lsr x8, x8, #4
    subs x10, x10, #1
    b.ne format_duration
    mov x0, #1
    mov x1, sp
    mov x2, #34
    mov x16, #4
    svc #0x80
    b.cs fail_write
    cmp x0, #34
    b.ne fail_write
stay_alive:
    b stay_alive
fail_open:
    mov x22, #79
    b failure
fail_dup:
    mov x22, #68
    b failure
fail_pid:
    mov x22, #80
    b failure
fail_write:
    mov x22, #87
    b failure
fail_select:
    mov x22, #83
    b failure
fail_time:
    mov x22, #84
    b failure
failure:
    // 保留原返回值，错误输出包含阶段和16位十六进制原值，不打印成功标记。
    mov x21, x0
    adrp x8, error_message@PAGE
    add x8, x8, error_message@PAGEOFF
    add x9, sp, #32
    mov x10, #26
copy_error:
    ldrb w11, [x8], #1
    strb w11, [x9], #1
    subs x10, x10, #1
    b.ne copy_error
    strb w22, [sp, #39]
    mov x8, x21
    add x9, sp, #56
    mov x10, #16
    adrp x12, hex_digits@PAGE
    add x12, x12, hex_digits@PAGEOFF
format_error:
    and x11, x8, #15
    ldrb w11, [x12, x11]
    strb w11, [x9], #-1
    lsr x8, x8, #4
    subs x10, x10, #1
    b.ne format_error
    mov x0, #1
    add x1, sp, #32
    mov x2, #26
    mov x16, #4
    svc #0x80
    b stay_alive
.section __TEXT,__const
console_path:
    .asciz "/dev/console"
live_message:
    .asciz "M15LIVE 00\n"
complete_message:
    .ascii "M15PASS 60\nM15NS 0000000000000000\n"
error_message:
    .ascii "M15ERR ? 0000000000000000\n"
hex_digits:
    .ascii "0123456789abcdef"
