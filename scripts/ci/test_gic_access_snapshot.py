"""Exercise the actual generated read-only snapshot against mapped RAM frames."""
from pathlib import Path
import importlib.util
import subprocess
import sys
import tempfile

repository=Path(sys.argv[1]).resolve()
spec=importlib.util.spec_from_file_location('guards',repository/'scripts/ci/apply_nonapple_guards.py')
m=importlib.util.module_from_spec(spec);spec.loader.exec_module(m)
body=m.MEIZU_GIC_SNAPSHOT
assert 'gic_write32' not in body and '__builtin_arm_wsr' not in body and 'ICC_IAR' not in body
assert body.count('__builtin_arm_rsr64("MPIDR_EL1")')==1
body=body.replace('__builtin_arm_rsr64("MPIDR_EL1")','fake_mpidr')
prefix=r'''
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <assert.h>
typedef uintptr_t vm_offset_t;
static vm_offset_t gicr_base,gicd_base,gicr_cpu_base[1];
static size_t gicr_size;
static uint64_t fake_mpidr;
static int cpu_number(void){return 0;}
#define GICR_FRAME_SIZE 0x20000
#define GICR_TYPER 8
#define GICR_TYPER_LAST 16
#define GICR_SGI_BASE 0x10000
#define GIC_INTID_VTIMER 19
#define GICD_CTLR 0
#define GICD_ISENABLER(n) (0x100+4*(n))
#define GICD_IGROUPR(n) (0x80+4*(n))
#define GICR_ISENABLER0 0x10100
#define GICR_IPRIORITYR(n) (0x10400+(n))
static _Alignas(8) uint8_t distributor[0x10000];
static _Alignas(8) uint8_t frames[4*GICR_FRAME_SIZE];
static uint32_t gic_read32(vm_offset_t address)
{
    uint32_t value;
    assert((address>=gicd_base && address+4<=gicd_base+sizeof(distributor)) ||
           (address>=gicr_base && address+4<=gicr_base+gicr_size));
    memcpy(&value,(void*)address,4);return value;
}
static void store32(uint8_t *base,size_t at,uint32_t value){memcpy(base+at,&value,4);}
static void store64(uint8_t *base,size_t at,uint64_t value){memcpy(base+at,&value,8);}
'''
tests=r'''
int main(void)
{
    uint64_t values[17],before[6];unsigned i;uint8_t copy[sizeof(frames)];
    memset(values,0,sizeof(values));for(i=0;i<6;i++)values[i]=100+i;
    memcpy(before,values,sizeof(before));
    memset(frames,0,sizeof(frames));memset(distributor,0,sizeof(distributor));
    gicd_base=(uintptr_t)distributor;gicr_base=(uintptr_t)frames;
    gicr_size=sizeof(frames);gicr_cpu_base[0]=gicr_base+GICR_FRAME_SIZE;
    fake_mpidr=0x80000000;
    store64(frames,8,(UINT64_C(7)<<32));
    store64(frames,GICR_FRAME_SIZE+8,16);
    store64(frames,2*GICR_FRAME_SIZE+8,0); /* Must be skipped after Last. */
    store32(frames,0x10100,1U<<19);
    store32(frames,GICR_FRAME_SIZE+0x10200,1U<<19);
    store32(frames,2*GICR_FRAME_SIZE+0x10100,1U<<19);
    frames[GICR_FRAME_SIZE+0x10413]=0xa0;
    store32(distributor,0,0x12);store32(distributor,0x100,0x80000);store32(distributor,0x80,0x1);
    memcpy(copy,frames,sizeof(frames));
    meizu_gic_delivery_snapshot(values);
    assert(memcmp(values,before,sizeof(before))==0);
    assert(values[6]==fake_mpidr && values[7]==0x12 && values[8]==0 && values[9]==16);
    assert(values[10]==0x80000 && values[11]==1 && values[12]==0xa0);
    assert(values[14]==2 && values[15]==2 && values[16]==1);
    assert(memcmp(copy,frames,sizeof(frames))==0);
    gicr_size=GICR_FRAME_SIZE;gicr_cpu_base[0]=gicr_base;
    meizu_gic_delivery_snapshot(values);
    assert(values[14]==0 && values[15]==0 && values[16]==1);
    gicr_size=0;meizu_gic_delivery_snapshot(values);
    for(i=7;i<17;i++)assert(values[i]==UINT64_MAX);
    puts("PASS GIC access snapshot: affinity masks, Last/span bounds, legacy offsets, unchanged frame data and prefix values");
    return 0;
}
'''
with tempfile.TemporaryDirectory(prefix='gic-access-') as directory:
    source=Path(directory)/'snapshot.c';output=Path(directory)/'snapshot'
    source.write_text(prefix+body+tests,encoding='utf-8')
    subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-g','-fsanitize=address,undefined',str(source),'-o',str(output)],check=True)
    subprocess.run([str(output)],check=True)
