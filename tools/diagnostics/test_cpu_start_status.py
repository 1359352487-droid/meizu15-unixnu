"""抽取CI实际cpu_start函数，在主机模型验证返回码及原路径副作用。"""
from pathlib import Path
import sys,subprocess,tempfile,importlib.util
project=Path(__file__).resolve().parents[2]
guard=project/'scripts/ci/apply_nonapple_guards.py'
if not guard.is_file():guard=Path(__file__).with_name('apply_nonapple_guards.py')
spec=importlib.util.spec_from_file_location('cpu_status_guards',guard);m=importlib.util.module_from_spec(spec);spec.loader.exec_module(m)
text=m.find(sys.argv[1],'osfmk/arm64/cpu.c').read_text(encoding='utf-8')
start=text.index('kern_return_t\ncpu_start(int cpu)\n{\n');end=text.index('\n}\n',start)+3
body=text[start:end];assert m.MEIZU_CPU_START_NEW in body
preamble=r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <stdio.h>
typedef int kern_return_t;
typedef uintptr_t vm_offset_t;
typedef uintptr_t vm_address_t;
typedef void *cpu_id_t;
typedef struct cpu_data cpu_data_t;
typedef struct model_thread {struct {cpu_data_t *CpuDatap;vm_address_t pcpu_data_base;} machine;} *thread_t;
typedef struct model_processor {thread_t startup_thread,idle_thread;} *processor_t;
struct cpu_data {
    processor_t processor;
    cpu_id_t cpu_id;
    vm_offset_t cpu_reset_handler;
    struct {void *cpu_nested_pmap;} cpu_pmap_cpu_data;
    thread_t cpu_active_thread;
};
typedef struct {uintptr_t cpu_data_paddr;cpu_data_t *cpu_data_vaddr;} cpu_data_entry_t;
static cpu_data_entry_t CpuDataEntries[2];
static cpu_data_t data[2];
static struct model_processor processors[2];
static struct model_thread threads[4];
static unsigned init_calls,coresight_calls,flush_calls,platform_calls,log_calls;
static int platform_result,log_enabled,target_cpu;
static const vm_offset_t start_cpu_paddr=0x10000;
#define PERCPU_GET_RELATIVE(member,kind,pointer) ((pointer)->processor)
#define __PERCPU_ADDR(kind) ((uintptr_t)0x2000)
#define KERN_SUCCESS 0
#define THREAD_NULL ((thread_t)0)
#define FALSE 0
static int cpu_number(void) {return 0;}
static bool processor_should_kprintf(processor_t processor,bool starting)
{assert(processor==&processors[target_cpu] && starting);return log_enabled!=0;}
static void kprintf(const char *format,...) {(void)format;++log_calls;}
static void cpu_machine_init(void) {++init_calls;}
static void configure_coresight_registers(cpu_data_t *pointer)
{assert(pointer==&data[target_cpu]);++coresight_calls;}
static void flush_dcache(vm_offset_t address,size_t size,int physical)
{
    assert(!physical);
    if(flush_calls==0) assert(address==(uintptr_t)&CpuDataEntries[1] && size==sizeof(cpu_data_entry_t));
    else assert(flush_calls==1 && address==(uintptr_t)&data[1] && size==sizeof(cpu_data_t));
    ++flush_calls;
}
static kern_return_t PE_cpu_start(cpu_id_t cpu,vm_offset_t start,vm_offset_t argument)
{assert(cpu==data[1].cpu_id && !start && !argument);++platform_calls;return platform_result;}
'''
main=r'''
int main(void)
{
    const int statuses[]={0,5,-1,0x40000001};
    for(unsigned kind=0;kind<2;++kind) for(unsigned log=0;log<2;++log)
    for(unsigned status=0;status<sizeof(statuses)/sizeof(statuses[0]);++status) {
        memset(data,0,sizeof(data));memset(processors,0,sizeof(processors));memset(threads,0,sizeof(threads));
        for(unsigned i=0;i<2;++i) {
            CpuDataEntries[i].cpu_data_vaddr=&data[i];data[i].processor=&processors[i];data[i].cpu_id=&data[i];
            processors[i].idle_thread=&threads[i*2];
            processors[i].startup_thread=kind?&threads[i*2+1]:NULL;
            data[i].cpu_pmap_cpu_data.cpu_nested_pmap=&data[i];
        }
        init_calls=coresight_calls=flush_calls=platform_calls=log_calls=0;
        platform_result=statuses[status];log_enabled=(int)log;target_cpu=0;
        assert(cpu_start(0)==KERN_SUCCESS);
        assert(init_calls==1 && coresight_calls==1 && !flush_calls && !platform_calls && log_calls==log);
        assert(!data[0].cpu_active_thread && !data[0].cpu_reset_handler);
        init_calls=coresight_calls=flush_calls=platform_calls=log_calls=0;target_cpu=1;
        assert(cpu_start(1)==(EXPECT_PROPAGATION?platform_result:KERN_SUCCESS));
        assert(!init_calls && coresight_calls==1 && flush_calls==2 && platform_calls==1 && log_calls==log);
        thread_t expected=kind?processors[1].startup_thread:processors[1].idle_thread;
        assert(data[1].cpu_active_thread==expected && data[1].cpu_reset_handler==start_cpu_paddr);
        assert(expected->machine.CpuDatap==&data[1]);
        assert(expected->machine.pcpu_data_base==(uintptr_t)&data[1]-(uintptr_t)0x2000);
#if !XNU_MONITOR
        assert(!data[1].cpu_pmap_cpu_data.cpu_nested_pmap);
#else
        assert(data[1].cpu_pmap_cpu_data.cpu_nested_pmap==&data[1]);
#endif
    }
    return 0;
}
'''
with tempfile.TemporaryDirectory(prefix='meizu-cpu-status-') as folder:
    folder=Path(folder)
    cases=[('generic',body,True,1,0),('generic-monitor',body,True,1,1),('other-platform',body,False,0,0),('legacy-baseline',body.replace(m.MEIZU_CPU_START_NEW,m.MEIZU_CPU_START_OLD,1),True,0,0)]
    for name,source,generic,propagate,monitor in cases:
        p=folder/(name+'.c');p.write_text(preamble+source+main,encoding='utf-8');exe=folder/name
        args=['cc','-std=c11','-Wall','-Wextra','-Werror','-g','-fsanitize=address,undefined','-DEXPECT_PROPAGATION='+str(propagate),'-DXNU_MONITOR='+str(monitor)]
        if generic:args+=['-DGENERIC_PSCI_SMP=1']
        subprocess.run(args+[str(p),'-o',str(exe)],check=True,timeout=60)
        subprocess.run([str(exe)],check=True,timeout=20)
        print('PASS actual cpu_start status model:',name,flush=True)
print('PASS actual cpu_start propagation: boot path unchanged, secondary platform errors preserved, startup/idle thread and cache preparation retained; legacy baseline reproduced')
