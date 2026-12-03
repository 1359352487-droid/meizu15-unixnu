from pathlib import Path
import importlib.util,subprocess,sys,tempfile

repo=Path(sys.argv[1]).resolve()
spec=importlib.util.spec_from_file_location('guard',repo/'scripts/ci/apply_nonapple_guards.py')
m=importlib.util.module_from_spec(spec);spec.loader.exec_module(m)
body=m.MEIZU_IODT_INTERRUPT_SNAPSHOT
for forbidden in ('setProperty(', 'release(', 'mdevadd(', 'gic_write'):assert forbidden not in body
prefix=r'''
#include <cstdint>
#include <cstring>
#include <cstdio>
#include <cassert>
extern "C" { uint64_t loader_probe_values[17],loader_stub_slot[4]; }
static unsigned copy_count;
static void test_bcopy(const void *a,void *b,size_t n){copy_count++;std::memcpy(b,a,n);}
#define bcopy test_bcopy
#define OSDynamicCast(type,p) static_cast<type*>(p)
static const char *gIODTInterruptParentKey="interrupt-parent",*gIODTInterruptCellKey="#interrupt-cells",*gIODTAddressCellKey="#address-cells",*gIODTPHandleKey="AAPL,phandle";
static void *gIODTPlane=(void*)0x1234;
struct OSData{uint32_t words[4];unsigned length;unsigned getLength(){return length;}void *getBytesNoCopy(){return words;}};
struct Property{const char *key;OSData *data;};
struct IORegistryEntry{
 const char *name;Property props[6];IORegistryEntry *parent;
 const char *getName(){return name;}
 OSData *getProperty(const char *key){for(auto &p:props)if(p.key && std::strcmp(p.key,key)==0)return p.data;return nullptr;}
};
static IORegistryEntry *IODTFindInterruptParent(IORegistryEntry *p,unsigned index){assert(index==0);return p->parent;}
static bool GetUInt32(IORegistryEntry *p,const char *key,uint32_t *out){auto d=p->getProperty(key);if(!d || d->length!=4)return false;std::memcpy(out,d->words,4);return true;}
'''
tests=r'''
int main(){
 char name[8]={'c','p','u','0','1','2','3','4'};
 OSData ints={{1,3,3848,0},12},cells={{3,0,0,0},4},address={{0,0,0,0},4},phandle={{1,0,0,0},4},controller={{0,0,0,0},0};
 IORegistryEntry parent={"intc",{{"#interrupt-cells",&cells},{"#address-cells",&address},{"AAPL,phandle",&phandle},{"interrupt-controller",&controller}},nullptr};
 IORegistryEntry child={name,{{"interrupt-parent",&phandle}},&parent};
 auto saved=child;auto original=ints;
 meizu_iodt_interrupt_snapshot(&child,&ints,true);
 assert(loader_probe_values[0]==1 && loader_probe_values[1]==12);
 uint64_t packed=0;std::memcpy(&packed,name,8);assert(loader_probe_values[2]==packed);
 assert(loader_probe_values[3]==0x63746e69 && loader_probe_values[4]==1);
 assert(loader_probe_values[5]==3 && loader_probe_values[6]==0 && loader_probe_values[7]==1);
 assert(loader_probe_values[8]==0 && loader_probe_values[9]==1 && loader_probe_values[10]==1);
 assert(loader_probe_values[11]==1 && loader_probe_values[12]==3 && loader_probe_values[13]==3848);
 assert(loader_probe_values[14]==0x1234 && loader_probe_values[15]==UINT32_MAX && loader_probe_values[16]==0);
 assert(copy_count==3 && std::memcmp(&child,&saved,sizeof(child))==0 && std::memcmp(&ints,&original,sizeof(ints))==0);
 ints.length=3;copy_count=0;meizu_iodt_interrupt_snapshot(&child,&ints,false);assert(copy_count==0);
 assert(loader_probe_values[11]==0 && loader_probe_values[12]==0 && loader_probe_values[13]==0);
 cells.length=8;child.parent=nullptr;child.name=nullptr;meizu_iodt_interrupt_snapshot(&child,&ints,true);
 assert(loader_probe_values[2]==0 && loader_probe_values[3]==0 && loader_probe_values[4]==0 && loader_probe_values[5]==UINT32_MAX);
 child.parent=&parent;meizu_iodt_interrupt_snapshot(&child,&ints,true);assert(loader_probe_values[5]==UINT32_MAX);
 puts("PASS generated interrupt snapshot: bounded names, short properties, missing parent, original node/data preserved");
}
'''
with tempfile.TemporaryDirectory(prefix='iodt-map-snapshot-') as directory:
    p=Path(directory);source=p/'probe.cpp';output=p/'probe'
    source.write_text(prefix+body+tests,encoding='utf-8')
    subprocess.run(['c++','-std=c++17','-Wall','-Wextra','-Werror','-Wno-missing-field-initializers','-g','-fsanitize=address,undefined',str(source),'-o',str(output)],check=True)
    subprocess.run([str(output)],check=True)
