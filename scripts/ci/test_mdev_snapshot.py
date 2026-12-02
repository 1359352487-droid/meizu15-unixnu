from pathlib import Path
import importlib.util,subprocess,sys,tempfile

repo=Path(sys.argv[1]).resolve()
spec=importlib.util.spec_from_file_location('guard',repo/'scripts/ci/apply_nonapple_guards.py')
m=importlib.util.module_from_spec(spec);spec.loader.exec_module(m)
body=m.MEIZU_MDEV_READBACK
for forbidden in ('mdevadd(', 'setProperty(', 'gic_write', '__builtin_arm_wsr', 'smc '):assert forbidden not in body
prefix=r'''
#include <cstdint>
#include <cstring>
#include <cassert>
#include <cstdio>
static uint64_t loader_stub_slot[4],loader_probe_values[17];
static uint32_t root_value=UINT32_MAX;
static int didRam=1,xchar=0;
static char rdBootVar[4]={'m','d','0',0};
static unsigned calls,copy_calls;
static void *gIODTPlane=(void*)1;
static uint64_t registry_range[2]={0x84000000,0x9000},raw_range[2]={0x85000000,0x9000};
struct OSData{unsigned length=16;unsigned getLength(){return length;}void *getBytesNoCopy(){return registry_range;}};
static OSData disk;
static bool chosen_present=true,map_present=true,disk_present=true;
struct IORegistryEntry{
 int refs=0;
 static IORegistryEntry *fromPath(const char *,void*);
 OSData *getProperty(const char *){calls++;return disk_present?&disk:nullptr;}
 void release(){assert(refs==1);refs--;}
};
static IORegistryEntry chosen,map;
IORegistryEntry *IORegistryEntry::fromPath(const char *p,void*){
 calls++;IORegistryEntry *entry=nullptr;
 if(std::strcmp(p,"/chosen")==0 && chosen_present)entry=&chosen;
 if(std::strcmp(p,"/chosen/memory-map")==0 && map_present)entry=&map;
 if(entry)entry->refs++;return entry;
}
#define OSSafeReleaseNULL(p) do{if(p){p->release();p=nullptr;}}while(0)
#define OSDynamicCast(type,p) static_cast<type*>(p)
using DTEntry=void*;
static constexpr int kSuccess=1;
static int lookup_status=1,property_status=1;
static unsigned raw_length=16;
static int SecureDTLookupEntry(void*,const char*,DTEntry *p){calls++;*p=(void*)1;return lookup_status;}
static int SecureDTGetProperty(DTEntry,const char*,const void **p,unsigned *n){calls++;*p=raw_range;*n=raw_length;return property_status;}
static int mdevlookup(int id){assert(id==0);calls++;return -1;}
static void test_bcopy(const void *p,void *out,size_t n){copy_calls++;assert(n==16);std::memcpy(out,p,n);}
#define bcopy test_bcopy
static void observe(){uint32_t *root=&root_value;
'''
tests=r'''
}
int main(){
 uint64_t before[17];for(unsigned i=0;i<17;i++)loader_probe_values[i]=before[i]=100+i;
 loader_stub_slot[2]=151;observe();assert(calls==0 && copy_calls==0);
 assert(std::memcmp(before,loader_probe_values,sizeof(before))==0);
 loader_stub_slot[2]=397;observe();
 assert(root_value==UINT32_MAX && loader_probe_values[0]==UINT32_MAX);
 assert(loader_probe_values[1]==0 && loader_probe_values[2]==1);
 assert(loader_probe_values[3]==1 && loader_probe_values[4]==1 && loader_probe_values[5]==1);
 assert(loader_probe_values[6]==16 && loader_probe_values[7]==registry_range[0] && loader_probe_values[8]==registry_range[1]);
 assert(loader_probe_values[9]==1 && loader_probe_values[10]==1 && loader_probe_values[11]==16);
 assert(loader_probe_values[12]==raw_range[0] && loader_probe_values[13]==raw_range[1]);
 assert(loader_probe_values[15]==0x30646d && loader_probe_values[16]==UINT32_MAX);
 assert(chosen.refs==0 && map.refs==0 && copy_calls==2);
 disk.length=8;raw_length=8;copy_calls=0;observe();
 assert(copy_calls==0 && loader_probe_values[7]==0 && loader_probe_values[12]==0);
 gIODTPlane=nullptr;lookup_status=0;calls=0;observe();
 assert(calls==2 && loader_probe_values[3]==0 && loader_probe_values[4]==0);
 assert(loader_probe_values[9]==0 && loader_probe_values[10]==UINT32_MAX);
 assert(chosen.refs==0 && map.refs==0 && root_value==UINT32_MAX);
 puts("PASS generated mdev snapshot: requested397 only, raw/registry fields, length guards, released references, root unchanged");
}
'''
with tempfile.TemporaryDirectory(prefix='mdev-snapshot-') as directory:
    p=Path(directory);source=p/'probe.cpp';output=p/'probe'
    source.write_text(prefix+body+tests,encoding='utf-8')
    subprocess.run(['c++','-std=c++17','-Wall','-Wextra','-Werror','-Wno-misleading-indentation','-g','-fsanitize=address,undefined',str(source),'-o',str(output)],check=True)
    subprocess.run([str(output)],check=True)
