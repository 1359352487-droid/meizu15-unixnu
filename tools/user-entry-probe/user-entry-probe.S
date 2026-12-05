// 独立用户态入口测试：保留既有write/exit行为，仅修正代码与入口对齐。
// 不是正式launchd；PID1退出会触发内核原有退出处理，部署前必须明确检查点。
.section __TEXT,__text,regular,pure_instructions
.p2align 2
.globl _start
_start:
    adrp x1, message@PAGE
    add x1, x1, message@PAGEOFF
    mov x0, #1
    mov x2, #5
    mov x16, #4
    svc #0x80
    mov x0, #0
    mov x16, #1
    svc #0x80
// 数据放在独立节，避免链接器按带字符串的37字节文本节尾对齐整个入口。
.section __TEXT,__const
message:
    .ascii "M15OK"
