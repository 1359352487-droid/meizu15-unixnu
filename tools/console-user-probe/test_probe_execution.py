"""执行真实Mach-O机器码，在SVC边界注入内核返回；不模拟为真机结果。"""
from pathlib import Path
import argparse
import json
import struct
from unicorn import Uc, UC_ARCH_ARM64, UC_MODE_ARM, UC_HOOK_INTR, UC_HOOK_CODE
from unicorn.arm64_const import UC_ARM64_REG_X0, UC_ARM64_REG_X1, UC_ARM64_REG_X2, UC_ARM64_REG_X16, UC_ARM64_REG_PC, UC_ARM64_REG_SP, UC_ARM64_REG_NZCV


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


def execute(path,opened_fd,open_errno=0,dup_errno=0,write_errno=0):
    segments,pc=image(path);uc=Uc(UC_ARCH_ARM64,UC_MODE_ARM)
    for address,span,raw in segments:
        uc.mem_map(address,span);uc.mem_write(address,raw)
    uc.mem_map(0x700000000,0x10000);uc.reg_write(UC_ARM64_REG_SP,0x70000fff0)
    calls=[];stopped=[]
    def result(value,error):
        uc.reg_write(UC_ARM64_REG_X0,value)
        uc.reg_write(UC_ARM64_REG_X1,0)
        uc.reg_write(UC_ARM64_REG_NZCV,(1<<29) if error else 0)
    def syscall(_uc,interrupt,_context):
        assert interrupt==2
        number=uc.reg_read(UC_ARM64_REG_X16)
        args=tuple(uc.reg_read(reg) for reg in (UC_ARM64_REG_X0,UC_ARM64_REG_X1,UC_ARM64_REG_X2))
        calls.append((number,args))
        if number==5:
            assert len(calls)==1 and bytes(uc.mem_read(args[0],13))==b'/dev/console\0'
            assert args[1:]==(1,0)
            result(open_errno if open_errno else opened_fd,open_errno)
        elif number==90:
            assert not open_errno and args[:2]==(opened_fd,1)
            result(dup_errno if dup_errno else 1,dup_errno)
        elif number==4:
            if open_errno:assert args==((1<<64)-1,open_errno,0)
            elif dup_errno:assert args==((1<<64)-2,dup_errno,0)
            else:
                assert args[0]==1 and args[2]==6
                assert bytes(uc.mem_read(args[1],6))==b'M15OK\n'
            result(write_errno if write_errno else 6,write_errno)
        else:raise AssertionError(('禁止未声明调用或PID1退出',number,args))
    def loop(_uc,address,size,_context):
        if calls and calls[-1][0]==4:
            instruction=bytes(uc.mem_read(address,size))
            assert instruction==b'\x00\x00\x00\x14','write之后应进入用户态驻留循环'
            stopped.append(address);uc.emu_stop()
    uc.hook_add(UC_HOOK_INTR,syscall);uc.hook_add(UC_HOOK_CODE,loop)
    uc.emu_start(pc,0,count=128)
    assert stopped and calls[-1][0]==4
    expected=[5,4] if open_errno else [5,90,4]
    assert [call[0] for call in calls]==expected
    return {'opened_fd':opened_fd,'open_errno':open_errno,'dup_errno':dup_errno,
            'write_errno':write_errno,'syscalls':expected,'write_entry':hex(stopped[0]-4),
            'write_saved_PC':hex(stopped[0]),'PID1_exit':False}


def verify(path):
    cases=[execute(path,fd) for fd in (0,1,2,7,100)]
    cases.extend(execute(path,0,open_errno=error) for error in (2,6,13,19,24))
    cases.extend(execute(path,0,dup_errno=error) for error in (9,13,24))
    cases.extend(execute(path,0,write_errno=error) for error in (5,6,9))
    print('PASS console probe machine code: open/dup2/write, fd0/fd1/other, carry errors, exact arguments, no PID1 exit')
    return {'cases':cases,'machine_code_execution':True,'hardware_verified':False}


if __name__=='__main__':
    parser=argparse.ArgumentParser();parser.add_argument('path');parser.add_argument('--output');args=parser.parse_args()
    report=verify(args.path)
    if args.output:Path(args.output).write_text(json.dumps(report,ensure_ascii=False,indent=2)+'\n',encoding='utf-8')
