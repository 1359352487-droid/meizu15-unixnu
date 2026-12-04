from pathlib import Path
import sys,importlib.util,subprocess,tempfile
repo=Path(sys.argv[1]).resolve()
spec=importlib.util.spec_from_file_location('guard',repo/'scripts/ci/apply_nonapple_guards.py')
m=importlib.util.module_from_spec(spec);spec.loader.exec_module(m)
prefix=r'''
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <assert.h>
#include <string.h>
#include <stdio.h>
uint64_t loader_stub_slot[4],loader_probe_values[17];
struct vfstable{char vfc_name[8];uint32_t vfc_vfsflags;void *vfc_mountroot;};
static void snapshot(int error,struct vfstable *vfsp,void *mp,void *rootvp,int rootdev,void *ctx){
'''
tests=r'''
}
int main(void){
 struct vfstable fs={{'m','o','c','k','f','s','X','Y'},0x80000004u,(void*)1};
 struct vfstable saved=fs;const int errors[]={0,5,22,-1};
 for(unsigned i=0;i<4;i++){
  loader_stub_slot[2]=450;snapshot(errors[i],&fs,(void*)0x1234,(void*)0x4321,0x1000000,(void*)0x1111);
  uint64_t name=0;memcpy(&name,fs.vfc_name,8);
  assert(loader_probe_values[0]==(uint32_t)errors[i] && loader_probe_values[1]==name);
  assert(loader_probe_values[2]==0x80000004u && loader_probe_values[3]==1);
  assert(loader_probe_values[4]==0x1234 && loader_probe_values[5]==0x4321 && loader_probe_values[6]==0x1000000 && loader_probe_values[7]==0x1111);
  for(unsigned j=8;j<17;j++)assert(loader_probe_values[j]==0);
  assert(!memcmp(&fs,&saved,sizeof(fs)));
 }
 fs.vfc_name[0]=0;fs.vfc_mountroot=NULL;snapshot(0,&fs,NULL,NULL,-1,NULL);
 assert(loader_probe_values[1]==0 && loader_probe_values[3]==0 && loader_probe_values[4]==0 && loader_probe_values[6]==UINT32_MAX);
 loader_stub_slot[2]=444;for(unsigned j=0;j<17;j++)loader_probe_values[j]=100+j;
 snapshot(5,NULL,NULL,NULL,0,NULL);
 for(unsigned j=0;j<17;j++)assert(loader_probe_values[j]==100+j);
 puts("PASS actual mount dispatch snapshot: errors and metadata preserved, bounded names, callback absent, only450 reads inputs");
}
'''
with tempfile.TemporaryDirectory(prefix='mount-dispatch-') as directory:
    r=Path(directory);p=r/'model.c';binary=r/'model'
    p.write_text(prefix+m.MEIZU_MOUNT_DISPATCH_SNAPSHOT+tests,encoding='utf-8')
    subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-g','-fsanitize=address,undefined',str(p),'-o',str(binary)],check=True)
    subprocess.run([str(binary)],check=True,timeout=8)
