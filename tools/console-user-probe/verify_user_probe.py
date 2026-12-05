"""验证静态ARM64测试入口与真实CodeDirectory页哈希，不改变信任策略。"""
from pathlib import Path
import argparse,hashlib,json,struct

def verify(path):
    raw=Path(path).read_bytes()
    assert len(raw)>=32,'Mach-O头不完整'
    magic,cpu,subtype,kind,count,size,flags,_=struct.unpack_from('<8I',raw)
    assert (magic,cpu,subtype,kind)==(0xfeedfacf,0x100000c,0,2),'必须为ARM64 MH_EXECUTE'
    assert size<=len(raw)-32 and 1<=count<=32
    at=32;segments=[];pc=None;text=None;signature=None;bad_dependencies=[]
    for index in range(count):
        assert at+8<=32+size
        cmd,length=struct.unpack_from('<II',raw,at);assert length>=8 and at+length<=32+size
        if cmd==0x19:
            assert length>=72
            name,va,span,off,nbytes,maxprot,prot,nsects,_=struct.unpack_from('<16sQQQQIIII',raw,at+8)
            assert nbytes<=span and off+nbytes<=len(raw) and length>=72+nsects*80
            assert va%4096==0 and span%4096==0 and off%4096==0,'段必须按4KiB对齐'
            segments.append((name.rstrip(b'\0').decode(),va,span,off,nbytes,prot))
            for n in range(nsects):
                section=at+72+n*80
                sect,seg,address,nbytes,offset,alignment=struct.unpack_from('<16s16sQQII',raw,section)
                if sect.rstrip(b'\0')==b'__text':
                    assert text is None and alignment>=2 and address%4==0 and offset%4==0,'ARM64文本/入口必须4字节对齐'
                    assert nbytes>0 and nbytes%4==0 and offset+nbytes<=len(raw)
                    text=(address,nbytes,offset,alignment)
        elif cmd==5:
            assert pc is None and length==288
            flavor,words=struct.unpack_from('<II',raw,at+8);assert (flavor,words)==(6,68)
            pc=struct.unpack_from('<Q',raw,at+16+32*8)[0]
        elif cmd==0x1d:
            assert length==16 and signature is None
            signature=struct.unpack_from('<II',raw,at+8)
        elif cmd in (0xe,0xc,0x80000018,0x8000001f,0x80000023,0x80000028):
            bad_dependencies.append(hex(cmd))
        at+=length
    assert at==32+size and text is not None and pc is not None and signature is not None
    assert not bad_dependencies,'测试入口不能依赖dyld、动态库或LC_MAIN'
    assert pc%4==0 and text[0]<=pc<text[0]+text[1],'ARM64 PC必须指向4字节对齐的文本'
    assert any(va<=pc<va+nbytes and prot&4 and not prot&2 for name,va,span,off,nbytes,prot in segments),'入口必须处于可执行不可写文件段'
    sigoff,sigsize=signature;assert sigoff+sigsize<=len(raw)
    sig=raw[sigoff:sigoff+sigsize];assert len(sig)>=12
    magic,length,num=struct.unpack_from('>III',sig);assert magic==0xfade0cc0 and 12+num*8<=length<=len(sig)
    directories=[];primary=False
    for n in range(num):
        slot,off=struct.unpack_from('>II',sig,12+n*8);assert off+8<=length
        blobmagic,bloblength=struct.unpack_from('>II',sig,off);assert bloblength>=8 and off+bloblength<=length
        if blobmagic!=0xfade0c02:continue
        blob=sig[off:off+bloblength];assert len(blob)>=44
        version,cdflags,hashoff,identifier,special,slots,limit=struct.unpack_from('>7I',blob,8)
        hashsize,hashtype,platform,pageshift=struct.unpack_from('4B',blob,36)
        assert cdflags&2,'必须为工具生成的ad-hoc测试签名'
        assert not cdflags&0x4000000,'禁止带CS_PLATFORM_BINARY的平台身份声明'
        assert 0<pageshift<=16 and limit==sigoff and hashtype in (1,2,3)
        assert identifier<len(blob) and b'\0' in blob[identifier:]
        page=1<<pageshift;assert slots==(limit+page-1)//page
        assert hashoff>=special*hashsize and hashoff+slots*hashsize<=len(blob)
        digest=(lambda data:hashlib.sha1(data).digest()) if hashtype==1 else (lambda data:hashlib.sha256(data).digest())
        assert hashsize==(20 if hashtype in (1,3) else 32)
        for i in range(slots):
            expected=digest(raw[i*page:min((i+1)*page,limit)])[:hashsize]
            assert blob[hashoff+i*hashsize:hashoff+(i+1)*hashsize]==expected,'签名页哈希不匹配'
        if slot==0:primary=True
        directories.append({'slot':hex(slot),'version':hex(version),'flags':hex(cdflags),'hash_type':hashtype,'pages':slots,'page_bytes':page,'code_limit':limit})
    assert primary and directories,'缺少主CodeDirectory'
    return {'sha256':hashlib.sha256(raw).hexdigest(),'bytes':len(raw),'entry_pc':hex(pc),'entry_aligned_4':True,'text':{'address':hex(text[0]),'bytes':text[1],'fileoff':text[2],'alignment_power':text[3]},'segments':segments,'code_directories':directories,'dyld_or_dylib_required':False,'hardware_executed':False,'scope':'入口布局与签名内容自洽；不证明内核信任、exec接受、用户态执行或正式iOS功能。'}

if __name__=='__main__':
    parser=argparse.ArgumentParser();parser.add_argument('path');parser.add_argument('--output');parser.add_argument('--expect-reject',action='store_true');a=parser.parse_args()
    if a.expect_reject:
        try:verify(a.path)
        except (AssertionError,struct.error,ValueError,IndexError) as error:print('PASS rejected invalid user probe:',str(error))
        else:raise AssertionError('预期拒绝却通过')
    else:
        report=verify(a.path)
        if a.output:Path(a.output).write_text(json.dumps(report,ensure_ascii=False,indent=2)+'\n',encoding='utf-8')
        print(json.dumps(report,ensure_ascii=False))
