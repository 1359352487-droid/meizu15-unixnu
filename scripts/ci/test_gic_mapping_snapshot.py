"""Check the actual generated helper's block stop and missing-map handling."""
from pathlib import Path
import importlib.util, subprocess, sys, tempfile

repo=Path(sys.argv[1]).resolve()
spec=importlib.util.spec_from_file_location('guards',repo/'scripts/ci/apply_nonapple_guards.py')
m=importlib.util.module_from_spec(spec);spec.loader.exec_module(m)
body=m.MEIZU_GIC_SNAPSHOT
for forbidden in ['gic_write32','__builtin_arm_wsr','ICC_IAR','smc ']: assert forbidden not in body
body='\n'.join(line for line in body.splitlines() if not line.startswith('#include'))
registers=['CurrentEL','MAIR_EL1','SCTLR_EL1','ICC_CTLR_EL1']
for i,reg in enumerate(registers):
    assert body.count('__builtin_arm_rsr64("'+reg+'")')==1
    body=body.replace('__builtin_arm_rsr64("'+reg+'")',f'fake_regs[{i}]')
prefix=r'''
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <assert.h>
typedef uintptr_t vm_offset_t;
typedef uint64_t tt_entry_t;
typedef struct { unsigned root,leaf; } pt_attr_t;
static pt_attr_t attributes={1,3};
static void *kernel_pmap;
#define pmap_get_pt_attr(pmap) (&attributes)
static unsigned pt_attr_root_level(const pt_attr_t *p){return p->root;}
static unsigned pt_attr_leaf_level(const pt_attr_t *p){return p->leaf;}
static _Alignas(8) uint8_t distributor[0x10000],frames[0x20000];
static vm_offset_t gicd_base,gicr_cpu_base[1];
static uint64_t descriptors[3][4],fake_regs[4]={4,0xff,0x123,0x400};
static unsigned calls[3],null_map;
static int cpu_number(void){return 0;}
#define GICR_SGI_BASE 0x10000
#define GIC_INTID_VTIMER 19
#define GICR_ISENABLER0 0x10100
#define GICR_IPRIORITYR(n) (0x10400+(n))
static tt_entry_t *pmap_ttne(void *p,unsigned level,vm_offset_t address){
 (void)p;unsigned index= address==gicd_base ? 0 : address==gicr_cpu_base[0] ? 1 : 2;
 assert(address==gicd_base || address==gicr_cpu_base[0] || address==gicr_cpu_base[0]+GICR_SGI_BASE);
 assert(level>=attributes.root && level<=attributes.leaf && level<4);
 for(unsigned n=attributes.root;n<level;n++)assert((descriptors[index][n]&3)==3);
 calls[index]++;
 return null_map==index+1 ? NULL : &descriptors[index][level];
}
static uint32_t gic_read32(vm_offset_t addr){
 assert(addr==gicr_cpu_base[0]+4 || addr==gicr_cpu_base[0]+0x10100 || addr==gicr_cpu_base[0]+0x10200);
 uint32_t value;memcpy(&value,(void*)addr,4);return value;
}
static void store32(uint8_t *p,unsigned offset,uint32_t value){memcpy(p+offset,&value,4);}
'''
tests=r'''
int main(void){
 uint64_t v[17],prefix[6]; uint8_t copy[sizeof(frames)];
 gicd_base=(uintptr_t)distributor;gicr_cpu_base[0]=(uintptr_t)frames;
 for(unsigned i=0;i<6;i++)v[i]=prefix[i]=100+i;
 for(unsigned i=0;i<3;i++)for(unsigned j=1;j<=3;j++)descriptors[i][j]=0x1003;
 descriptors[0][3]=0x17a00c0f; /* page */
 descriptors[1][2]=0x17b00c0d; /* block, MUST NOT descend */
 descriptors[2][1]=0;          /* invalid, MUST NOT descend */
 store32(frames,4,0x1234);frames[0x10413]=0x80;
 store32(frames,0x10100,0);store32(frames,0x10200,1U<<19);
 memcpy(copy,frames,sizeof(frames));
 meizu_gic_delivery_snapshot(v);
 assert(memcmp(v,prefix,sizeof(prefix))==0 && memcmp(copy,frames,sizeof(frames))==0);
 for(unsigned i=0;i<4;i++)assert(v[6+i]==fake_regs[i]);
 assert(v[10]==descriptors[0][3] && v[11]==descriptors[1][2] && v[12]==0);
 assert(calls[0]==3 && calls[1]==2 && calls[2]==1);
 assert(v[13]==0x1234 && v[14]==0x80 && v[15]==0 && v[16]==(1U<<19));
 null_map=1;meizu_gic_delivery_snapshot(v);assert(v[10]==UINT64_MAX);
 attributes.root=3;attributes.leaf=2;
 assert(meizu_gic_mapping_descriptor(gicd_base)==UINT64_MAX);
 attributes.root=1;attributes.leaf=4;
 assert(meizu_gic_mapping_descriptor(gicd_base)==UINT64_MAX);
 gicr_cpu_base[0]=0;meizu_gic_delivery_snapshot(v);
 for(unsigned i=10;i<17;i++)assert(v[i]==UINT64_MAX);
 assert(memcmp(v,prefix,sizeof(prefix))==0 && memcmp(copy,frames,sizeof(frames))==0);
 puts("PASS generated mapping snapshot: block/invalid/null stop, bounds, preserved prefix, unchanged MMIO");
 return 0;
}
'''
with tempfile.TemporaryDirectory(prefix='gic-mapping-') as directory:
    source=Path(directory)/'snapshot.c';binary=Path(directory)/'snapshot'
    source.write_text(prefix+body+tests,encoding='utf-8')
    subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-g','-fsanitize=address,undefined',str(source),'-o',str(binary)],check=True)
    subprocess.run([str(binary)],check=True)
