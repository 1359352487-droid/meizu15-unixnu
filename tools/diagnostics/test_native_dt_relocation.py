"""用实际原生PE_slide函数和实际补丁片段核对两处DT基址。"""
from pathlib import Path
import sys,subprocess,tempfile,importlib.util
project=Path(__file__).resolve().parents[2];guard=project/'scripts/ci/apply_nonapple_guards.py'
if not guard.is_file():guard=Path(__file__).with_name('apply_nonapple_guards.py')
spec=importlib.util.spec_from_file_location('dt_guards',guard);m=importlib.util.module_from_spec(spec);spec.loader.exec_module(m)
root=sys.argv[1]
vm=m.find(root,'osfmk/arm64/arm_vm_init.c').read_text(encoding='utf-8')
pe=m.find(root,'pexpert/arm/pe_init.c').read_text(encoding='utf-8')
assert vm.count(m.SECUREDT_PATCH)==1
assert 'SecureDTInit((void const *)((uintptr_t)args->deviceTreeP' not in vm
start=pe.index('void\nPE_slide_devicetree(vm_offset_t slide)\n{\n');end=pe.index('\n}\n',start)+3
slide=pe[start:end]
assert slide.count('PE_state.deviceTreeHead =')==1 and slide.count('SecureDTInit(')==1
assert 'InitIOKit(PE_state.deviceTreeHead);' in pe
fixed=m.SECUREDT_PATCH[len(m.SECUREDT_ANCHOR):]
legacy=m.MEIZU_SECUREDT_PREVIOUS[len(m.SECUREDT_ANCHOR):]
preamble=r'''
#include <assert.h>
#include <stdint.h>
#include <stddef.h>
typedef uintptr_t vm_offset_t;
static struct {int initialized;void *deviceTreeHead;size_t deviceTreeSize;} PE_state;
static void const *secure_root;
static size_t secure_size;
static unsigned secure_calls,slide_calls;
static uintptr_t gVirtBase,gPhysBase;
struct boot_args {void *deviceTreeP;size_t deviceTreeLength;};
static void SecureDTInit(void const *root,size_t size)
{secure_root=root;secure_size=size;++secure_calls;}
'''
# 计数插入只用于模型，不改变实际函数的原表达式。
slide_counted=slide.replace('assert(PE_state.initialized);','assert(PE_state.initialized);\n ++slide_calls;',1)
model=r'''
static void fixed(struct boot_args *args)
{
    (void)args;
FIXED
}
static void legacy(struct boot_args *args)
{
LEGACY
}
int main(void)
{
    const uintptr_t physical[]={0x81000000,0xd0379000,0x100000000ULL};
    const uintptr_t deltas[]={0,0xfffffff000000000ULL,0xffff000000000000ULL};
    for(unsigned p=0;p<3;++p) for(unsigned d=0;d<3;++d) {
        struct boot_args args={(void *)physical[p],0x3450};
        uintptr_t wanted=physical[p]+deltas[d];
        gPhysBase=0x80000000;gVirtBase=gPhysBase+deltas[d];
        PE_state.initialized=1;PE_state.deviceTreeHead=args.deviceTreeP;PE_state.deviceTreeSize=args.deviceTreeLength;
        secure_calls=slide_calls=0;SecureDTInit(args.deviceTreeP,args.deviceTreeLength);fixed(&args);
        assert((uintptr_t)PE_state.deviceTreeHead==wanted && (uintptr_t)secure_root==wanted);
        assert(secure_size==args.deviceTreeLength && PE_state.deviceTreeSize==args.deviceTreeLength);
        assert(args.deviceTreeP==(void *)physical[p] && secure_calls==2 && slide_calls==1);
        /* 旧基线只更新解析器；非零重定位时，原生IOKit输入仍停留在物理地址。 */
        PE_state.deviceTreeHead=args.deviceTreeP;secure_calls=slide_calls=0;
        SecureDTInit(args.deviceTreeP,args.deviceTreeLength);legacy(&args);
        assert((uintptr_t)secure_root==wanted && PE_state.deviceTreeHead==args.deviceTreeP);
        assert((secure_root==PE_state.deviceTreeHead)==(deltas[d]==0));
        assert(secure_calls==2 && slide_calls==0);
    }
    return 0;
}
'''.replace('FIXED',fixed).replace('LEGACY',legacy)
with tempfile.TemporaryDirectory(prefix='meizu-dt-relocation-') as folder:
    source=Path(folder)/'test.c';exe=Path(folder)/'test'
    source.write_text(preamble+slide_counted+model,encoding='utf-8')
    subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-g','-fsanitize=address,undefined',str(source),'-o',str(exe)],check=True,timeout=60)
    subprocess.run([str(exe)],check=True,timeout=20)
print('PASS actual native DT relocation: PE and SecureDT share relocated root and length; boot args preserved; physical-only legacy mismatch reproduced; no second relocation in tested path')
