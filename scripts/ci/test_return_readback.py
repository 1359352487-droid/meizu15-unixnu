"""Compile and execute the actual renderer/checkpoint bodies with host stubs."""
from pathlib import Path
import importlib.util
import subprocess
import sys
import tempfile

repository=Path(sys.argv[1]).resolve()
driver=(repository/'edk2-msm-overlay/DarwinBootPkg/Driver/DarwinBoot.c').read_text(encoding='utf-8')
signature='STATIC\nVOID\nDarwinShowKernelLog (\n'
_,found,tail=driver.partition(signature)
body,closing,_=tail.partition('\n}\n')
assert found and closing
renderer=signature+body+'\n}\n'
assert 'gBS' not in renderer and 'DiagDraw (' not in renderer
spec=importlib.util.spec_from_file_location('guard',repository/'scripts/ci/apply_nonapple_guards.py')
guard=importlib.util.module_from_spec(spec);spec.loader.exec_module(guard)

renderer_prelude=r'''
#include <assert.h>
#include <stdint.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#define STATIC static
#define VOID void
#define IN
#define CONST const
#define MAX_UINT64 UINT64_MAX
typedef uint64_t UINT64;
typedef uintptr_t UINTN;
typedef uint8_t UINT8;
typedef char CHAR8;
static struct {
    UINT64 Returned,Reason,FaultX3,FaultX4,FaultX5,FaultX6,FaultX7,LogAddress,LogLength;
} DarwinSavedContext;
static UINT64 mSlotDump[4];
static const UINT64 video[6]={1,0,4320,1080,1920,32};
static struct {UINTN row,limit; const UINT8 *pointer; char text[512];} draws[16];
static unsigned count;
static void AsciiSPrint(char *out,size_t size,const char *format,...)
{
    va_list args;int n;
    va_start(args,format);n=vsnprintf(out,size,format,args);va_end(args);
    assert(n>=0 && (size_t)n<size);
}
static void DiagDrawRaw(const UINT64 *v,const UINT8 *text,UINTN limit,UINTN row)
{
    size_t i=0;
    assert(v==video && count<16);
    draws[count].row=row;draws[count].limit=limit;draws[count].pointer=text;
    while (i<limit && text[i] && i<sizeof(draws[count].text)-1) {
        draws[count].text[i]=(char)text[i];++i;
    }
    draws[count].text[i]=0;++count;
}
static void reset(void)
{
    memset(&DarwinSavedContext,0,sizeof(DarwinSavedContext));
    memset(draws,0,sizeof(draws));count=0;
    mSlotDump[2]=412;
}
'''
renderer_tests=r'''
int main(void)
{
    unsigned char log[700];const char *snapshot="rw0 0\nrw1 123\nrw2 456\nrw3 100000000\nrw4 1\nrw5 2\nrw6 0\nrw7 18446744073709551615\nrw8 1023\nrw9 1\n";
    reset();DarwinShowKernelLog(video);
    assert(count==1 && draws[0].row==0 && strstr(draws[0].text,"ret 0 reason 0"));

    reset();DarwinSavedContext.Returned=1;DarwinSavedContext.Reason=2;DarwinSavedContext.FaultX3=412;
    memset(log,'X',sizeof(log));log[400]=0;
    memcpy(log+550,snapshot,strlen(snapshot));
    DarwinSavedContext.LogAddress=(uintptr_t)log;DarwinSavedContext.LogLength=550+strlen(snapshot);
    DarwinShowKernelLog(video);
    assert(count==4 && strstr(draws[0].text,"last cp 412"));
    assert(draws[3].row==6 && draws[3].pointer==log+550);
    assert(strcmp(draws[3].text,snapshot)==0 && strstr(draws[3].text,"rw0 0"));

    reset();DarwinSavedContext.Returned=1;DarwinSavedContext.Reason=1;
    DarwinSavedContext.FaultX3=0x96000005;DarwinSavedContext.FaultX4=0x12345678;
    DarwinShowKernelLog(video);
    assert(count==4 && strstr(draws[1].text,"x3 0000000096000005"));
    assert(strstr(draws[1].text,"x4 0000000012345678"));
    assert(strstr(draws[2].text,"checkpoint 412"));
    assert(strstr(draws[3].text,"log empty"));

    reset();DarwinSavedContext.Returned=1;DarwinSavedContext.LogAddress=UINT64_MAX-8;
    DarwinSavedContext.LogLength=16;DarwinShowKernelLog(video);
    assert(count==4 && strstr(draws[3].text,"invalid log range"));
    reset();DarwinSavedContext.Returned=1;DarwinSavedContext.LogAddress=1;
    DarwinSavedContext.LogLength=2*1024*1024+1;DarwinShowKernelLog(video);
    assert(count==4 && strstr(draws[3].text,"invalid log range"));

    reset();DarwinSavedContext.Returned=1;memcpy(log,"short log\n",10);
    DarwinSavedContext.LogAddress=(uintptr_t)log;DarwinSavedContext.LogLength=10;
    DarwinShowKernelLog(video);
    assert(count==4 && draws[3].pointer==log && draws[3].limit==10);
    puts("PASS framebuffer-only return renderer: metadata, indexed snapshot, NUL, empty and corrupt log bounds");
    return 0;
}
'''
checkpoint_prelude=r'''
#include <stdint.h>
#include <assert.h>
#include <stdio.h>
#include <string.h>
static uint64_t loader_last_checkpoint,loader_stub_slot[4],loader_probe_values[10];
static struct {const char *prefix;uint64_t value;} events[16];
static unsigned count,jumps;
static uint64_t reason,code;
static void loader_log_number(const char *prefix,uint64_t value)
{assert(count<16);events[count].prefix=prefix;events[count].value=value;++count;}
static void loader_jump(uint64_t r,uint64_t c){++jumps;reason=r;code=c;}
'''
checkpoint_tests=r'''
int main(void)
{
    unsigned i;const char *expected[]={"rw0 ","rw1 ","rw2 ","rw3 ","rw4 ","rw5 ","rw6 ","rw7 ","rw8 ","rw9 "};
    loader_stub_slot[2]=412;loader_probe_values[0]=0;
    for(i=1;i<10;++i)loader_probe_values[i]=100+i;
    loader_checkpoint(411);assert(count==1 && !jumps && loader_last_checkpoint==411);
    count=0;loader_checkpoint(412);
    assert(count==11 && jumps==1 && reason==2 && code==412);
    for(i=0;i<10;++i){assert(strcmp(events[i+1].prefix,expected[i])==0);assert(events[i+1].value==loader_probe_values[i]);}
    assert(events[1].value==0);
    count=0;jumps=0;loader_stub_slot[2]=413;loader_checkpoint(413);
    assert(count==1 && jumps==1 && code==413 && strcmp(events[0].prefix,"cp ")==0);
    count=0;jumps=0;loader_stub_slot[2]=0;loader_checkpoint(412);
    assert(count==1 && !jumps); /* No added logging on a real sleep attempt. */
    puts("PASS requested412 snapshot serialization: indexed zeros, ordinary checkpoints and non-requested path");
    return 0;
}
'''

wait_prelude=r"""
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
static uint64_t loader_probe_values[10],deadline=123,timeout=100000000;
static int meizuRootWait=1,requested=1,mode;
static unsigned samples,checkpoints,errors;
static uint64_t counter,reads;
static uint64_t mach_absolute_time(void){return 10;}
static int loader_probe_is_requested(uint64_t n){assert(n==412);return requested;}
static void loader_checkpoint(uint64_t n){assert(n==412);++checkpoints;}
static void loader_log_number(const char *p,uint64_t n){assert(!strcmp(p,"rw_wait_error "));errors=(unsigned)n;}
static uint64_t read_reg(const char *name){
 if(!strcmp(name,"CNTFRQ_EL0"))return mode==1?0:19200000;
 if(!strcmp(name,"CNTPCT_EL0")){
  ++reads;
  if(mode==2)return UINT64_MAX-5;
  if(mode==3)return 50;
  counter+=100000;return counter;
 }
 ++samples;
 if(!strcmp(name,"CNTV_CVAL_EL0"))return UINT64_MAX;
 if(!strcmp(name,"ICC_HPPIR1_EL1"))return 1023;
 if(!strcmp(name,"ICC_IGRPEN1_EL1"))return 1;
 return 0;
}
"""
wait_body=guard.root_wait_probe_text(412,'').replace('__builtin_arm_rsr64','read_reg')
wait_tests=r"""
int main(void){
 for(mode=0;mode<4;++mode){
  counter=reads=samples=checkpoints=errors=0;run_wait();
  assert(checkpoints==1 && samples==7 && loader_probe_values[7]==UINT64_MAX);
  if(mode==0){assert(counter>=2980000 && reads<100 && errors==0);}
  if(mode==1){assert(reads==1 && errors==1);}
  if(mode==2){assert(reads==1 && errors==2);}
  if(mode==3){assert(reads==50000001 && errors==3);}
 }
 requested=0;reads=samples=errors=0;run_wait();assert(reads==0 && samples==3 && !errors);
 meizuRootWait=0;reads=samples=0;run_wait();assert(reads==0 && samples==0);
 puts("PASS actual 412 body: time bound, fixed iteration bound, zero frequency, overflow, request-only new samples");
 return 0;
}
"""
wait_source=wait_prelude+'static void run_wait(void){\n'+wait_body+'}\n'+wait_tests

with tempfile.TemporaryDirectory(prefix='meizu-return-') as temporary:
    out=Path(temporary)
    for name,source in [('renderer',renderer_prelude+renderer+renderer_tests),
                        ('checkpoint',checkpoint_prelude+guard.LOADER_CHECKPOINT_NEW+checkpoint_tests),
                        ('wait',wait_source)]:
        c=out/(name+'.c');exe=out/name;c.write_text(source,encoding='utf-8')
        subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-g','-fsanitize=address,undefined',str(c),'-o',str(exe)],check=True)
        subprocess.run([str(exe)],check=True)
