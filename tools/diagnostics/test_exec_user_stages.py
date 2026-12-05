"""验证实际诊断插入块的请求/PID门控、errno保持及输入状态只读。"""
from pathlib import Path
import sys,importlib.util,re,subprocess,tempfile,os,json
project=Path(__file__).resolve().parents[2];guard=project/'scripts/ci/apply_nonapple_guards.py'
if not guard.is_file():guard=Path(__file__).with_name('apply_nonapple_guards.py')
spec=importlib.util.spec_from_file_location('exec_guards',guard);m=importlib.util.module_from_spec(spec);spec.loader.exec_module(m)
root=sys.argv[1]
exec_source=m.find(root,'bsd/kern/kern_exec.c').read_text(encoding='utf-8')
sys_source=m.find(root,'bsd/dev/arm/systemcalls.c').read_text(encoding='utf-8')
for text in (exec_source,sys_source):assert m.MEIZU_EXEC_DECLARATIONS in text
assert m.MEIZU_EXEC_RETURN_NEW in exec_source
for block in (m.MEIZU_USER_ENTRY,m.MEIZU_USER_BEFORE,m.MEIZU_USER_AFTER):assert sys_source.count(block)==1
for number,anchor,where in m.MEIZU_EXEC_STAGES:
    marker='\tif (loader_stub_slot[2] >= 530 && loader_stub_slot[2] <= 539) loader_checkpoint(%d);\n' % number
    assert exec_source.count(marker)==1
# 还原后再运行真实补丁函数，应逐字重获CI实际文件，证明检查覆盖完整插入逻辑。
clean_exec=exec_source.replace(m.MEIZU_EXEC_DECLARATIONS,'',1).replace(m.MEIZU_EXEC_RETURN_NEW,m.MEIZU_EXEC_RETURN_OLD,1)
clean_exec=re.sub(r'^\tif \(loader_stub_slot\[2\] >= 530 && loader_stub_slot\[2\] <= 539\) loader_checkpoint\(53[0-4]\);\n','',clean_exec,flags=re.M)
clean_sys=sys_source.replace(m.MEIZU_EXEC_DECLARATIONS,'',1)
for block in (m.MEIZU_USER_ENTRY,m.MEIZU_USER_BEFORE,m.MEIZU_USER_AFTER):clean_sys=clean_sys.replace(block,'',1)
preamble=r'''
#include <stdint.h>
#include <string.h>
#include <assert.h>
enum {SYS_write=4,SYS_exit=1,SYS_open=5,SYS_dup2=90};
typedef int proc_t;
static uint64_t loader_stub_slot[4];
static unsigned calls,logs;static uint64_t stages[8];
static int mock_errno,exec_calls;
struct saved {uint64_t pc,x[29];int is64;};
struct userthread {int uu_rval[2];};
static int is_saved_state64(struct saved *state){return state->is64;}
static struct saved *saved_state64(struct saved *state){return state;}
static void loader_checkpoint(uint64_t n){assert(calls<8);stages[calls++]=n;}
static void loader_log_number(const char *prefix,uint64_t n)
{assert(prefix && strlen(prefix)<=16);(void)n;++logs;}
static int execve(proc_t p,void *args,int *retval)
{assert(p==1 && args && retval);++exec_calls;retval[0]=0x1234;return mock_errno;}
'''
exec_block='static int modeled_exec(void)\n{\n int error,retval[2]={0};proc_t p=1;int init_exec_args=0;\n'+m.MEIZU_EXEC_RETURN_NEW+'}\n'
sysblock='static void modeled_syscall(int pid,unsigned short syscode,struct saved *state,int error,struct userthread *uthread)\n{\n'+m.MEIZU_USER_ENTRY+m.MEIZU_USER_BEFORE+m.MEIZU_USER_AFTER+'}\n'
main=r'''
int main(void)
{
 const uint64_t requests[]={0,152,529,530,535,538,539,540,551,552,553,554,UINT64_MAX};
 const unsigned short codes[]={0,1,4,5,6,90,65535};
 const int errors[]={0,2,8,13,-1,-2};
 for(unsigned r=0;r<sizeof(requests)/sizeof(requests[0]);++r){
  loader_stub_slot[2]=requests[r];
  for(unsigned e=0;e<sizeof(errors)/sizeof(errors[0]);++e){
   calls=logs=0;exec_calls=0;mock_errno=errors[e];
   assert(modeled_exec()==mock_errno && exec_calls==1);
   unsigned scoped=requests[r]>=530 && requests[r]<=539;
   assert(calls==scoped && logs==scoped);if(scoped)assert(stages[0]==535);
  }
  for(unsigned pid=0;pid<3;++pid)for(unsigned bit=0;bit<2;++bit)
  for(unsigned c=0;c<sizeof(codes)/sizeof(codes[0]);++c){
   struct saved state={0},before;struct userthread thread={{7,8}},saved_thread=thread;
   state.pc=0x100003fecULL;state.x[0]=1;state.x[1]=0x100003ff8ULL;state.x[2]=5;state.is64=(int)bit;before=state;
   calls=logs=0;modeled_syscall((int)pid,codes[c],&state,9,&thread);
   unsigned scoped=pid==1 && bit && ((requests[r]>=530 && requests[r]<=539 && (codes[c]==1 || codes[c]==4 || codes[c]==5 || codes[c]==90)) || (requests[r]==552 && codes[c]==90) || (requests[r]==553 && codes[c]==4));
   assert(!memcmp(&state,&before,sizeof(state)) && !memcmp(&thread,&saved_thread,sizeof(thread)));
   if(!scoped)assert(!calls && !logs);
   else {assert(logs==8);assert(stages[0]==536);unsigned at=1;
    if(codes[c]==1)assert(stages[at++]==539);
    assert(stages[at++]==537 && stages[at++]==538);
    if(requests[r]==552 && codes[c]==90)assert(stages[at++]==552);
    if(requests[r]==553 && codes[c]==4)assert(stages[at++]==553);
    assert(calls==at);
   }
  }
 }
 return 0;
}
'''
with tempfile.TemporaryDirectory(prefix='meizu-exec-stages-') as folder:
    folder=Path(folder);ep=folder/'kern_exec.c';sp=folder/'systemcalls.c'
    ep.write_text(clean_exec,encoding='utf-8');sp.write_text(clean_sys,encoding='utf-8')
    assert m.trace_meizu_init_exec(ep,sp)
    assert ep.read_text(encoding='utf-8')==exec_source and sp.read_text(encoding='utf-8')==sys_source
    assert not m.trace_meizu_init_exec(ep,sp)
    source=folder/'model.c';source.write_text(preamble+exec_block+sysblock+main,encoding='utf-8');exe=folder/'model'
    subprocess.run(json.loads(os.environ.get('MEIZU_DIAGNOSTIC_COMPILER','["cc"]'))+['-std=c11','-Wall','-Wextra','-Werror','-g','-fsanitize='+os.environ.get('MEIZU_DIAGNOSTIC_SANITIZERS','address,undefined'),str(source),'-o',str(exe)],check=True,timeout=60)
    subprocess.run([str(exe)],check=True,timeout=20)
print('PASS actual exec/user stages: requests530-539 plus552dup2/553write, PID1 ARM64 only, real exec errno preserved, registers/rvals read-only, exact source roundtrip and idempotence')
