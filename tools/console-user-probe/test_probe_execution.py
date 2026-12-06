"""执行实际机器码验证60次路径、单调时钟换算及错误拒绝，不模拟为真机计时。"""
from pathlib import Path
import argparse
import hashlib
import json
import struct
from capstone import Cs,CS_ARCH_ARM64,CS_MODE_ARM
from unicorn import Uc,UC_ARCH_ARM64,UC_MODE_ARM,UC_HOOK_INTR,UC_HOOK_CODE
from unicorn.arm64_const import UC_ARM64_REG_X0,UC_ARM64_REG_X1,UC_ARM64_REG_X2,UC_ARM64_REG_X3,UC_ARM64_REG_X4,UC_ARM64_REG_X16,UC_ARM64_REG_X23,UC_ARM64_REG_SP,UC_ARM64_REG_NZCV

MASK=(1<<64)-1
MACH89=(-89)&MASK

class StackAlignmentFault(Exception):
    def __init__(self,pc,sp,instruction):self.pc,self.sp,self.instruction=pc,sp,instruction

def image(path):
    raw=Path(path).read_bytes();header=struct.unpack_from('<8I',raw)
    assert header[:4]==(0xfeedfacf,0x100000c,0,2)
    at=32;segments=[];pc=None
    for _ in range(header[4]):
        cmd,length=struct.unpack_from('<II',raw,at)
        if cmd==25:
            name,va,span,offset,size,*_=struct.unpack_from('<16sQQQQIIII',raw,at+8)
            if name.rstrip(b'\0')!=b'__PAGEZERO':segments.append((va,span,raw[offset:offset+size]))
        if cmd==5:pc=struct.unpack_from('<Q',raw,at+16+32*8)[0]
        at+=length
    assert pc is not None
    return segments,pc

def execute(path,fd=0,initial_sp=0x16fdffe10,failure=None,numer=125,denom=3,
            start_ticks=0x123456789,end_ticks=None,mach_carry=False):
    if end_ticks is None:end_ticks=start_ticks+1440000000
    segments,pc=image(path);uc=Uc(UC_ARCH_ARM64,UC_MODE_ARM);decoder=Cs(CS_ARCH_ARM64,CS_MODE_ARM)
    for va,span,raw in segments:uc.mem_map(va,span);uc.mem_write(va,raw)
    uc.mem_map(0x16fdf0000,0x10000);uc.reg_write(UC_ARM64_REG_SP,initial_sp)
    parameters=bytes(range(32));uc.mem_write(initial_sp,parameters)
    expected_sp=(initial_sp&~15)-64
    calls=[];counts={};writes=[];faults=[];stopped=[];stack_accesses=[]
    regs=(UC_ARM64_REG_X0,UC_ARM64_REG_X1,UC_ARM64_REG_X2,UC_ARM64_REG_X3,UC_ARM64_REG_X4)
    def syscall(_uc,interrupt,_context):
        assert interrupt==2
        n=uc.reg_read(UC_ARM64_REG_X16);args=tuple(uc.reg_read(reg) for reg in regs)
        counts[n]=counts.get(n,0)+1;occurrence=counts[n];calls.append(n);carry=False
        if n==5:
            assert calls==[5] and bytes(uc.mem_read(args[0],13))==b'/dev/console\0' and args[1:3]==(1,0)
            result=fd
        elif n==90:assert args[:2]==(fd,1);result=1
        elif n==20:assert calls==[5,90,20];result=1
        elif n==MACH89:
            assert calls==[5,90,20,MACH89] and args[0]==expected_sp+32
            assert bytes(uc.mem_read(args[0],8))==bytes(8),'timebase输出区必须先置零'
            uc.mem_write(args[0],struct.pack('<II',numer,denom));result=0;carry=mach_carry
        elif n==116:
            assert args[:2]==(0,0) and args[2]==expected_sp+40
            assert counts[n]<=2
            tick=start_ticks if counts[n]==1 else end_ticks
            uc.mem_write(args[2],struct.pack('<Q',tick));result=0
        elif n==93:
            assert args[:4]==(0,0,0,0) and args[4]==expected_sp+16
            assert bytes(uc.mem_read(args[4],16))==struct.pack('<QQ',1,0)
            uc.mem_write(args[4],bytes(16));result=0
        elif n in (397,4):
            assert args[0]==1 and args[2] in (11,26,34)
            payload=bytes(uc.mem_read(args[1],args[2]));writes.append(payload);result=args[2]
            if n==397:assert payload.startswith(b'M15LIVE ') and len(payload)==11
            else:assert (payload.startswith(b'M15PASS 60\nM15NS ') and len(payload)==34) or (payload.startswith(b'M15ERR ') and len(payload)==26)
        else:raise AssertionError(('禁止额外调用或PID1退出',n,args))
        if failure and (n,occurrence)==failure[:2]:result,carry=failure[2:];faults.append((n,occurrence))
        for reg in regs[1:]:uc.reg_write(reg,0xdeadbeef)
        uc.reg_write(UC_ARM64_REG_X0,result);uc.reg_write(UC_ARM64_REG_X1,0)
        uc.reg_write(UC_ARM64_REG_NZCV,(1<<29) if carry else 0)
    def instruction(_uc,address,size,_context):
        op=next(decoder.disasm(bytes(uc.mem_read(address,size)),address))
        if '[sp' in op.op_str and op.mnemonic.startswith(('ld','st')):
            current=uc.reg_read(UC_ARM64_REG_SP)
            if current%16:raise StackAlignmentFault(address,current,op.mnemonic+' '+op.op_str)
            assert current==expected_sp;stack_accesses.append(address)
        if bytes(uc.mem_read(address,size))==b'\x00\x00\x00\x14':stopped.append(address);uc.emu_stop()
    uc.hook_add(UC_HOOK_INTR,syscall);uc.hook_add(UC_HOOK_CODE,instruction)
    uc.emu_start(pc,0,count=40000)
    assert stopped and stack_accesses and uc.reg_read(UC_ARM64_REG_X23)==initial_sp
    assert bytes(uc.mem_read(initial_sp,len(parameters)))==parameters
    math_error=None
    if numer==0:math_error=0
    elif denom==0:math_error=0
    elif end_ticks<start_ticks:math_error=end_ticks
    elif (end_ticks-start_ticks)*numer>MASK:math_error=end_ticks-start_ticks
    if failure or math_error is not None:
        if failure:
            assert len(faults)==1
            stage={5:b'O',90:b'D',20:b'P',4:b'W',397:b'W',93:b'S',116:b'T',MACH89:b'T'}[failure[0]]
            value=failure[2]
            seen=0;at=None
            for i,n in enumerate(calls):
                if n==failure[0]:seen+=1
                if n==failure[0] and seen==failure[1]:at=i;break
            assert at is not None and calls[at+1:]==[4]
        else:stage=b'T';value=math_error;assert calls[-1]==4
        expected_error=b'M15ERR '+stage+b' '+f'{value:016x}'.encode()+b'\n'
        assert writes[-1]==expected_error,{'failure':failure,'expected':expected_error,'actual':writes[-1]}
        assert not any(w.startswith(b'M15PASS') for w in writes[:-1]) or (failure and failure[:2]==(4,1))
        elapsed=None
    else:
        elapsed=(end_ticks-start_ticks)*numer//denom
        assert calls==[5,90,20,MACH89,116]+[v for _ in range(60) for v in (397,93)]+[397,116,4]
        assert writes==[f'M15LIVE {i:02d}\n'.encode() for i in range(61)]+[b'M15PASS 60\nM15NS '+f'{elapsed:016x}'.encode()+b'\n']
    return {'initial_sp':hex(initial_sp),'fd':fd,'injected_failure':failure,'timebase':[numer,denom],
        'start_ticks':start_ticks,'end_ticks':end_ticks,'expected_reported_nanoseconds':elapsed,
        'select_requests':counts.get(93,0),'last_output':writes[-1].decode().strip(),
        'original_parameter_sp_preserved':True,'sp_memory_accesses_aligned':True,'PID1_exit':False,
        'native_time_verified':False}

def verify(path):
    cases=[execute(path,fd=fd,initial_sp=sp) for sp in (0x16fdffe10,0x16fdffe08) for fd in (0,1,7,100)]
    failures=[(5,1,13,True),(90,1,9,True),(90,1,2,False),(20,1,38,True),(20,1,2,False),
        (397,1,9,True),(397,1,10,False),(397,2,5,True),(397,61,10,False),
        (4,1,5,True),(4,1,33,False),(93,1,4,True),(93,1,22,True),(93,1,1,False),
        (93,30,4,True),(93,60,4,True),(MACH89,1,5,False),(116,1,14,True),(116,2,14,True)]
    cases.extend(execute(path,initial_sp=sp,failure=f) for sp in (0x16fdffe10,0x16fdffe08) for f in failures)
    timing=[{'numer':0},{'denom':0},{'start_ticks':10,'end_ticks':9},
        {'numer':0xffffffff,'denom':1,'start_ticks':0,'end_ticks':MASK},
        {'numer':1,'denom':1,'start_ticks':0,'end_ticks':60000000001},
        {'numer':1,'denom':3,'start_ticks':0,'end_ticks':180000000001},
        {'mach_carry':True}]
    cases.extend(execute(path,initial_sp=sp,**kw) for sp in (0x16fdffe10,0x16fdffe08) for kw in timing)
    legacy=Path(__file__).with_name('legacy-unaligned.macho')
    assert hashlib.sha256(legacy.read_bytes()).hexdigest()=='ce193181dc9f0fa03e8375be5b31edd1cb4d6d5f6de814209d3c943f04dcf6ee'
    try:execute(legacy,initial_sp=0x16fdffe08)
    except StackAlignmentFault as fault:assert fault.pc==0x100003e68 and fault.sp==0x16fdffdc8
    else:raise AssertionError('必须复现旧入口对齐故障')
    assert len(cases)==60
    print('PASS timed60 machine code: real call ABI, 60 waits, exact nanosecond report, arithmetic failures, original SP, legacy fault reproduction')
    return {'sha256':hashlib.sha256(Path(path).read_bytes()).hexdigest(),'cases':cases,'machine_code_execution':True,
        'final_write4_only_after_60_successful_waits_and_time_measurement':True,
        'legacy_alignment_regression':{'matches_hardware_554':True},'hardware_verified':False,
        'scope':'实际机器码注入timebase和时钟返回验证路径、换算和错误处理；真实时钟及经过时间仍需手机结果'}

if __name__=='__main__':
    parser=argparse.ArgumentParser();parser.add_argument('path');parser.add_argument('--output');args=parser.parse_args()
    report=verify(args.path)
    if args.output:Path(args.output).write_text(json.dumps(report,ensure_ascii=False,indent=2)+'\n',encoding='utf-8')
