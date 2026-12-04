"""编译实际生成的441诊断，验证挂载返回语义和输出边界。"""
from pathlib import Path
import importlib.util,subprocess,sys,tempfile

repo=Path(sys.argv[1]).resolve()
spec=importlib.util.spec_from_file_location('guard',repo/'scripts/ci/apply_nonapple_guards.py')
m=importlib.util.module_from_spec(spec);spec.loader.exec_module(m)
original='''extern void loader_checkpoint(uint64_t n);
static int mount_attempt(void) {
    int err;
    do {
\t\tif (0 == (err = vfs_mountroot())) {
            successes++;
            break;
        }
        failures++;
    } while (0);
    return err;
}
'''
prefix=r'''
#include <stdint.h>
#include <assert.h>
#include <stdio.h>
uint64_t loader_probe_values[17],loader_stub_slot[4];
static unsigned calls,successes,failures,checkpoints;
static int injected;
static int vfs_mountroot(void){calls++;return injected;}
void loader_checkpoint(uint64_t n){assert(n==441);checkpoints++;assert(loader_probe_values[0]==(uint32_t)injected);}
'''
tests=r'''
int main(void){
 const int errors[]={0,5,22,-1};const unsigned requests[]={151,397,412,440,441,442};
 for(unsigned a=0;a<sizeof(errors)/sizeof(errors[0]);a++){
  for(unsigned b=0;b<sizeof(requests)/sizeof(requests[0]);b++){
   injected=errors[a];loader_stub_slot[2]=requests[b];calls=successes=failures=checkpoints=0;
   for(unsigned i=0;i<17;i++)loader_probe_values[i]=1000+i;
   int result=mount_attempt();
   assert(result==injected && calls==1 && successes==(injected==0) && failures==(injected!=0));
   assert(checkpoints==(requests[b]==441));
   if(requests[b]==441){for(unsigned i=1;i<17;i++)assert(loader_probe_values[i]==0);}
   else{for(unsigned i=0;i<17;i++)assert(loader_probe_values[i]==1000+i);}
  }
 }
 puts("PASS actual mount return: one mount call, errno and success/failure branches preserved, only441 snapshot, zero fields cleared");
}
'''
serialization_prefix=r'''
#include <stdint.h>
#include <assert.h>
#include <stdio.h>
#include <string.h>
uint64_t loader_probe_values[17],loader_stub_slot[4],loader_last_checkpoint;
static unsigned lines,jumps;static uint64_t last_values[17];
static void loader_log_number(const char *name,uint64_t value){
 if(!strcmp(name,"cp ")){assert(lines==0);lines++;return;}
 char expected[16];snprintf(expected,sizeof(expected),"rw%u ",lines-1);
 assert(lines>=1 && lines<=17 && !strcmp(name,expected));last_values[lines-1]=value;lines++;
}
static void loader_jump(uint64_t reason,uint64_t n){assert(reason==2 && n==loader_stub_slot[2]);jumps++;}
'''
serialization_tests=r'''
int main(void){
 for(unsigned n=1;n<=450;n++){
  lines=jumps=0;loader_stub_slot[2]=n;for(unsigned i=0;i<17;i++)loader_probe_values[i]=i%2?0:i;
  loader_checkpoint(n);
  int wanted=n==397 || n==412 || n==440 || n==441 || n==450;
  assert(lines==(wanted?18u:1u) && jumps==1);
  if(wanted)for(unsigned i=0;i<17;i++)assert(last_values[i]==loader_probe_values[i]);
  lines=jumps=0;loader_stub_slot[2]=n+1;loader_checkpoint(n);assert(lines==1 && jumps==0);
 }
 puts("PASS actual checkpoint serialization: only397/412/440/441/450, seventeen ordered fields including zeros, unmatched requests return");
}
'''
with tempfile.TemporaryDirectory(prefix='mount-return-') as directory:
    r=Path(directory);fixture=r/'bsd_init.c';fixture.write_text(original,encoding='utf-8')
    assert m.add_meizu_mount_return(fixture)
    patched=fixture.read_text(encoding='utf-8');assert not m.add_meizu_mount_return(fixture)
    declarations='extern uint64_t loader_probe_values[17];\nextern uint64_t loader_stub_slot[4];\n'
    assert patched.replace(declarations,'',1).replace(m.MEIZU_MOUNT_RETURN,'\t\tif (0 == (err = vfs_mountroot())) {\n',1)==original
    for label,source in [('mount',prefix+patched+tests),('serialization',serialization_prefix+m.LOADER_CHECKPOINT_NEW+serialization_tests)]:
        p=r/(label+'.c');binary=r/label;p.write_text(source,encoding='utf-8')
        subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-g','-fsanitize=address,undefined',str(p),'-o',str(binary)],check=True)
        subprocess.run([str(binary)],check=True,timeout=8)
