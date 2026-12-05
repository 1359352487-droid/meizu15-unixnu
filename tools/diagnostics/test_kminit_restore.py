"""检查CI实际BSD源码保留原生调用，直接编译实际kminit函数体验证状态依赖。"""
from pathlib import Path
import importlib.util
import json
import os
import subprocess
import sys
import tempfile

project=Path(__file__).resolve().parents[2]
guard=project/'scripts/ci/apply_nonapple_guards.py'
if not guard.is_file():guard=Path(__file__).with_name('apply_nonapple_guards.py')
spec=importlib.util.spec_from_file_location('restore_guards',guard)
m=importlib.util.module_from_spec(spec);spec.loader.exec_module(m)
root=sys.argv[1]
bsd=m.find(root,'bsd/kern/bsd_init.c').read_text(encoding='utf-8')
km=m.find(root,'bsd/dev/arm/km.c').read_text(encoding='utf-8')
assert bsd.count('\tkminit();\n')==1
assert '/* kminit(); */' not in bsd and 'meizu15: kminit() never returns' not in bsd
assert '\tkminit();\n\tloader_checkpoint(175);\n' in bsd
start=km.index('void\nkminit(void)\n{');end=km.index('\n}',start)+2
function=km[start:end]
assert 'km_tty[0] = ttymalloc();' in function
assert 'km_tty[0]->t_dev = makedev(12, 0);' in function
assert 'initialized = 1;' in function
call='\tkminit();\n'
legacy="""\t/*
\t * meizu15: kminit() never returns here.
\t *
\t * The call map puts kminit() immediately before checkpoint 175.
\t * Keeping the probe lets us test whether bypassing the module loader
\t * advances this mockfs bring-up.
\t */
\t/* kminit(); */
"""
body='''
#include <assert.h>
#include <stddef.h>
struct tty {unsigned t_dev;};
static struct tty storage;
static struct tty *km_tty[1];
static unsigned initialized,allocations,devices,checkpoints;
static struct tty *ttymalloc(void)
{assert(!km_tty[0] && !initialized);++allocations;return &storage;}
static unsigned makedev(unsigned major,unsigned minor)
{assert(km_tty[0]==&storage && !initialized && major==12 && minor==0);++devices;return 0x12345678;}
static void loader_checkpoint(unsigned n)
{assert(n==175 && initialized==1 && km_tty[0]==&storage && storage.t_dev==0x12345678);++checkpoints;}
'''+function+'''
static void actual_bsd_region(void)
{
'''+bsd[bsd.index(call):bsd.index(call)+len(call+'\tloader_checkpoint(175);\n')]+'''
}
int main(void)
{
 /* 旧跳过路径缺失初始化状态，不能以经过175证明控制台对象存在。 */
 assert(!km_tty[0] && !initialized && !allocations);
 actual_bsd_region();
 assert(allocations==1 && devices==1 && checkpoints==1 && initialized==1);
 return 0;
}
'''
with tempfile.TemporaryDirectory(prefix='meizu-kminit-restore-') as folder:
    folder=Path(folder);source=folder/'bsd_init.c';source.write_text(bsd,encoding='utf-8')
    assert not m.restore_meizu_kminit(source)
    source.write_text(bsd.replace(call,legacy,1),encoding='utf-8')
    assert m.restore_meizu_kminit(source)
    assert source.read_text(encoding='utf-8')==bsd
    assert not m.restore_meizu_kminit(source)
    model=folder/'model.c';model.write_text(body,encoding='utf-8')
    compiler=json.loads(os.environ.get('MEIZU_DIAGNOSTIC_COMPILER','["cc"]'))
    executable=folder/'model'
    subprocess.run(compiler+['-std=c11','-Wall','-Wextra','-Werror','-g',
        '-fsanitize='+os.environ.get('MEIZU_DIAGNOSTIC_SANITIZERS','address,undefined'),
        str(model),'-o',str(executable)],check=True,timeout=60)
    subprocess.run([str(executable)],check=True,timeout=20)
print('PASS actual kminit restoration: original call once before175, actual allocator/dev/init body, legacy null-state regression, source roundtrip and idempotence; no hardware claim')
