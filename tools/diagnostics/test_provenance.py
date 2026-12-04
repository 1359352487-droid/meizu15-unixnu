from pathlib import Path
import tempfile,subprocess,importlib.util,struct,hashlib

r=Path(__file__).resolve().parent
spec=importlib.util.spec_from_file_location('provenance',r/'record_kernel_provenance.py')
m=importlib.util.module_from_spec(spec);spec.loader.exec_module(m)
def git(*args):return subprocess.check_output(['git',*map(str,args)],text=True,encoding='utf-8').strip()
def initialize(path):
    path.mkdir(parents=True);git('init','--quiet',path)
    (path/'initial.txt').write_text('fixture '+path.name,encoding='utf-8')
    git('-C',path,'add','initial.txt');git('-C',path,'-c','user.name=fixture','-c','user.email=fixture@example.invalid','-c','commit.gpgsign=false','commit','--quiet','-m','fixture')
    return git('-C',path,'rev-parse','HEAD')
with tempfile.TemporaryDirectory(prefix='kernel-provenance-') as directory:
    root=Path(directory);project=root/'project';hakios=root/'hakios';source=hakios/'xnu-src/xnu-8796.121.2'
    project_commit=initialize(project);hakios_commit=initialize(hakios);apple_commit=initialize(source)
    assert len({project_commit,hakios_commit,apple_commit})==3
    p=source/'bsd/kern/bsd_init.c';p.parent.mkdir(parents=True);p.write_text('patched source',encoding='utf-8')
    input_file=project/'inputs/meizu15-8plus.adt';input_file.parent.mkdir();input_file.write_bytes(b'adt fixture')
    (project/'.gh-token').write_text('excluded fixture value',encoding='utf-8')
    assert m.discover_source(hakios)==source
    before=m.record(project,hakios,source,'before-build')
    assert before['project']['commit']==project_commit and before['hakios']['commit']==hakios_commit and before['apple_xnu']['commit']==apple_commit
    assert before['patched_sources']['bsd/kern/bsd_init.c']['sha256']==hashlib.sha256(b'patched source').hexdigest()
    assert '.gh-token' not in str(before)
    p.write_text('changed patched source',encoding='utf-8')
    kernel=source/'BUILD/obj/DEVELOPMENT_ARM64_BCM2837/mach.development.bcm2837';kernel.parent.mkdir(parents=True)
    raw=bytearray(104);raw+=b'Darwin Kernel Version fixture: xnu-8796.121.2\0'
    struct.pack_into('<8I',raw,0,0xfeedfacf,0x0100000c,0,2,1,72,0,0)
    struct.pack_into('<II16sQQQQiiII',raw,32,25,72,b'__TEXT',0x100000000,0x1000,0,len(raw),5,5,0,0)
    kernel.write_bytes(raw)
    dwarf=kernel.parent/(kernel.name+'.dSYM')/'Contents/Resources/DWARF'/kernel.name;dwarf.parent.mkdir(parents=True);dwarf.write_bytes(b'debug fixture')
    assert m.discover_kernel(source)==kernel
    after=m.record(project,hakios,source,'after-build',kernel)
    assert after['apple_xnu']==before['apple_xnu'] and after['patched_sources']!=before['patched_sources']
    assert after['linked_kernel']['sha256']==hashlib.sha256(raw).hexdigest()
    assert not after['hardware_boot_verified']
    second_source=hakios/'xnu-src/xnu-extra/bsd/kern';second_source.mkdir(parents=True)
    (second_source/'bsd_init.c').write_text('another source',encoding='utf-8')
    try:m.discover_source(hakios)
    except AssertionError:pass
    else:raise AssertionError('多个源码目录不能任意选一个')
    child=source/'bsd'
    try:m.git_identity(child)
    except AssertionError:pass
    else:raise AssertionError('子目录不能误记成父仓库版本')
    another=source/'second/mach.development.bcm2837';another.parent.mkdir();another.write_bytes(raw)
    try:m.discover_kernel(source)
    except AssertionError:pass
    else:raise AssertionError('多个内核不能任意选一个')
    another.unlink()
    invalids=[b'not a kernel']
    debug=bytearray(raw);struct.pack_into('<I',debug,12,10);invalids.append(debug)
    truncated=bytearray(raw);struct.pack_into('<I',truncated,20,0xfffffff0);invalids.append(truncated)
    no_text=bytearray(raw);no_text[40:56]=bytes(16);invalids.append(no_text)
    for blob in invalids:
        kernel.write_bytes(blob)
        try:m.record(project,hakios,source,'after-build',kernel)
        except AssertionError:pass
        else:raise AssertionError('无效或调试产物不能被记录为链接内核')
print('PASS provenance: separate repo identities, patched-content hashes, real kernel vs dSYM, invalid/ambiguous inputs rejected')
