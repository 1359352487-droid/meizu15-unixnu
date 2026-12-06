"""执行实际Mach-O机器码验证控制流与ABI；注入返回不代表真机休眠或稳定性。"""
from pathlib import Path
import argparse
import hashlib
import json
import struct
from unicorn import Uc, UC_ARCH_ARM64, UC_MODE_ARM, UC_HOOK_INTR, UC_HOOK_CODE
from unicorn.arm64_const import UC_ARM64_REG_X23, UC_ARM64_REG_X0, UC_ARM64_REG_X1, UC_ARM64_REG_X2, UC_ARM64_REG_X3, UC_ARM64_REG_X4, UC_ARM64_REG_X16, UC_ARM64_REG_SP, UC_ARM64_REG_NZCV


from capstone import Cs, CS_ARCH_ARM64, CS_MODE_ARM

class StackAlignmentFault(Exception):
    def __init__(self,pc,sp,instruction):
        self.pc,self.sp,self.instruction=pc,sp,instruction
        super().__init__(hex(pc),hex(sp),instruction)

def image(path):
    raw=Path(path).read_bytes();header=struct.unpack_from('<8I',raw)
    assert header[:4]==(0xfeedfacf,0x100000c,0,2)
    at=32;segments=[];pc=None
    for _ in range(header[4]):
        command,length=struct.unpack_from('<II',raw,at)
        if command==0x19:
            name,va,span,offset,size,*_=struct.unpack_from('<16sQQQQIIII',raw,at+8)
            if name.rstrip(b'\0')!=b'__PAGEZERO':segments.append((va,span,raw[offset:offset+size]))
        if command==5:pc=struct.unpack_from('<Q',raw,at+16+32*8)[0]
        at+=length
    assert pc is not None
    return segments,pc


def execute(path, fd=0, failure=None, initial_sp=0x16fdffe10):
    segments,pc=image(path);uc=Uc(UC_ARCH_ARM64,UC_MODE_ARM);decoder=Cs(CS_ARCH_ARM64,CS_MODE_ARM)
    for address,span,raw in segments:
        uc.mem_map(address,span);uc.mem_write(address,raw)
    uc.mem_map(0x16fdf0000,0x10000);uc.reg_write(UC_ARM64_REG_SP,initial_sp)
    parameter_bytes=bytes(range(32))
    uc.mem_write(initial_sp,parameter_bytes)
    stack_accesses=[]
    expected_sp=(initial_sp & ~15)-64
    calls=[];writes=[];counts={};stopped=[];faults=[]
    regs=(UC_ARM64_REG_X0,UC_ARM64_REG_X1,UC_ARM64_REG_X2,UC_ARM64_REG_X3,UC_ARM64_REG_X4)
    def syscall(_uc,interrupt,_context):
        assert interrupt==2
        number=uc.reg_read(UC_ARM64_REG_X16)
        args=tuple(uc.reg_read(reg) for reg in regs)
        counts[number]=counts.get(number,0)+1
        occurrence=counts[number];calls.append(number)
        if number==5:
            assert len(calls)==1 and bytes(uc.mem_read(args[0],13))==b'/dev/console\0'
            assert args[1:3]==(1,0)
            value=fd
        elif number==90:
            assert args[:2]==(fd,1);value=1
        elif number==20:
            assert calls==[5,90,20];value=1
        elif number in (4,397):
            assert args[0]==1 and args[2] in (11,26)
            payload=bytes(uc.mem_read(args[1],args[2]));writes.append(payload);value=args[2]
            if number==397:assert payload.startswith(b'M15LIVE ') and args[2]==11
            else:assert payload==b'M15PASS 60\n' or payload.startswith(b'M15ERR ')
        elif number==93:
            assert args[:4]==(0,0,0,0) and args[4]!=0
            assert bytes(uc.mem_read(args[4],16))==struct.pack('<QQ',1,0)
            # 模拟内核可能消耗用户结构，下一次调用必须重新初始化。
            uc.mem_write(args[4],bytes(16));value=0
        else:raise AssertionError(('禁止额外调用或PID1退出',number,args))
        error=False
        if failure and (number,occurrence)==failure[:2]:
            value,error=failure[2:];faults.append((number,occurrence))
        # 干扰临时寄存器以验证程序不依赖跨系统调用保存的临时值。
        for reg in regs[1:]:uc.reg_write(reg,0xdeadbeef)
        uc.reg_write(UC_ARM64_REG_X0,value)
        uc.reg_write(UC_ARM64_REG_X1,0)
        uc.reg_write(UC_ARM64_REG_NZCV,(1<<29) if error else 0)
    def loop(_uc,address,size,_context):
        # Unicorn不默认强制硬件SCTLR.SA0；逐条检查实际机器码的SP寻址访问。
        instruction=next(decoder.disasm(bytes(uc.mem_read(address,size)),address))
        if '[sp' in instruction.op_str and instruction.mnemonic.startswith(('ld','st')):
            current_sp=uc.reg_read(UC_ARM64_REG_SP)
            if current_sp % 16:
                raise StackAlignmentFault(address,current_sp,instruction.mnemonic+' '+instruction.op_str)
            assert current_sp==expected_sp
            stack_accesses.append(address)
        if bytes(uc.mem_read(address,size))==b'\x00\x00\x00\x14':
            stopped.append(address);uc.emu_stop()
    uc.hook_add(UC_HOOK_INTR,syscall);uc.hook_add(UC_HOOK_CODE,loop)
    uc.emu_start(pc,0,count=30000)
    assert uc.reg_read(UC_ARM64_REG_X23)==initial_sp,'原始入口参数栈指针必须保留'
    assert uc.reg_read(UC_ARM64_REG_SP)==expected_sp and stack_accesses
    assert bytes(uc.mem_read(initial_sp,len(parameter_bytes)))==parameter_bytes,'入口参数不可被工作栈覆盖'
    assert stopped,'必须进入用户态驻留，不能退出PID1或无限打印'
    if failure:
        assert len(faults)==1
        assert writes[-1].startswith(b'M15ERR ') and writes[-1].endswith(b'\n')
        stage={5:b'O',90:b'D',20:b'P',4:b'W',93:b'S',397:b'W'}[failure[0]]
        assert writes[-1]==b'M15ERR '+stage+b' '+f'{failure[2]:016x}'.encode()+b'\n'
        assert not any(w==b'M15PASS 60\n' for w in writes[:-1]) or failure[:2]==(4,1)
        # 失败之后仅能尝试一次诊断输出，不得继续计数、休眠或宣称通过。
        failed_at=None
        seen=0
        for i,n in enumerate(calls):
            if n==failure[0]:seen+=1
            if n==failure[0] and seen==failure[1]:failed_at=i;break
        assert calls[failed_at+1:]==[4]
    else:
        assert calls[:3]==[5,90,20] and counts[93]==60 and counts[397]==61 and counts[4]==1
        assert writes==[f'M15LIVE {n:02d}\n'.encode() for n in range(61)]+[b'M15PASS 60\n']
        assert calls[3:]==[v for _ in range(60) for v in (397,93)]+[397,4]
    return {'initial_sp':hex(initial_sp),'working_sp':hex(expected_sp),'original_parameter_sp_preserved':True,
            'sp_memory_accesses_aligned':True,'fd':fd,'injected_failure':failure,'calls':len(calls),
            'sleep_requests':counts.get(93,0),'last_output':writes[-1].decode().strip(),
            'PID1_exit':False,'native_time_verified':False}


def verify(path):
    cases=[execute(path,fd=fd,initial_sp=sp) for sp in (0x16fdffe10,0x16fdffe08) for fd in (0,1,7,100)]
    failures=[(5,1,13,True),(90,1,9,True),(90,1,2,False),
        (20,1,38,True),(20,1,2,False),(397,1,9,True),(397,1,10,False),
        (397,2,5,True),(397,61,10,False),(4,1,5,True),(4,1,10,False),
        (93,1,4,True),(93,1,22,True),(93,1,1,False),(93,30,4,True),(93,60,4,True)]
    cases.extend(execute(path,failure=f,initial_sp=sp) for sp in (0x16fdffe10,0x16fdffe08) for f in failures)
    legacy=Path(__file__).with_name('legacy-unaligned.macho')
    assert hashlib.sha256(legacy.read_bytes()).hexdigest()=='ce193181dc9f0fa03e8375be5b31edd1cb4d6d5f6de814209d3c943f04dcf6ee'
    try:execute(legacy,initial_sp=0x16fdffe08)
    except StackAlignmentFault as fault:
        assert fault.pc==0x100003e68 and fault.sp==0x16fdffdc8 and fault.instruction=='str x9, [sp]'
        regression={'pc':hex(fault.pc),'sp':hex(fault.sp),'instruction':fault.instruction,'matches_hardware_554':True}
    else:raise AssertionError('必须复现旧机器码在真机入口SP下的对齐故障')
    print('PASS completion return553 machine code: write397 numbered logs, write4 final/error only; original SP preserved, both entry alignments, old SP fault reproduced; checked PID1, exact select93 ABI, 60 waits, 61 ordered markers, errno/short-write rejection, no PID1 exit')
    return {'sha256':hashlib.sha256(Path(path).read_bytes()).hexdigest(),
        'final_write4_only_after_60_successful_waits_and_61_successful_numbered_writes':True,'legacy_alignment_regression':regression,'cases':cases,'machine_code_execution':True,'hardware_verified':False,
        'scope':'只验证实际机器码在注入系统调用返回时的控制流，真实时间、中断、调度和稳定性须真机确认'}


if __name__=='__main__':
    parser=argparse.ArgumentParser();parser.add_argument('path');parser.add_argument('--output');args=parser.parse_args()
    report=verify(args.path)
    if args.output:Path(args.output).write_text(json.dumps(report,ensure_ascii=False,indent=2)+'\n',encoding='utf-8')
