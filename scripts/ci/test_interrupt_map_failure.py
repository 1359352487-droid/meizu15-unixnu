"""编译实际补丁后的原生映射函数，复现照片拓扑并检查合法路由。"""
from pathlib import Path
import importlib.util,subprocess,sys,tempfile

repo=Path(sys.argv[1]).resolve()
spec=importlib.util.spec_from_file_location('guard',repo/'scripts/ci/apply_nonapple_guards.py')
m=importlib.util.module_from_spec(spec);spec.loader.exec_module(m)
original=(repo/'scripts/ci/fixtures/iodt-map-one-original.cpp').read_text(encoding='utf-8')
prefix=r'''
#include <cstdint>
#include <cstring>
#include <cassert>
#include <cstdio>
#include <map>
#include <string>
#include <vector>
#include <stdexcept>
using UInt32=uint32_t;using IOItemCount=uint32_t;
#define LIBKERN_RETURNS_RETAINED
#define OSDynamicCast(type,p) static_cast<type*>(p)
#define unexpected(a) { a; }
static const char *gIODTInterruptCellKey="#interrupt-cells",*gIODTAddressCellKey="#address-cells";
struct OSData {
 std::vector<UInt32> storage;void *data=nullptr;unsigned length=0;
 OSData(std::initializer_list<UInt32> values):storage(values){data=storage.data();length=storage.size()*4;}
 void *getBytesNoCopy(){return data;}unsigned getLength(){return length;}
 static OSData *withBytesNoCopy(void *p,unsigned n){auto result=new OSData({});result->data=p;result->length=n;return result;}
};
struct OSSymbol {const char *name;};
static unsigned reads=0;
struct IORegistryEntry {
 const char *name;std::map<std::string,OSData*> props;IORegistryEntry *parent;
 OSData *getProperty(const char *key){if(++reads>64)throw std::runtime_error("repeated parent");auto it=props.find(key);return it==props.end()?nullptr:it->second;}
};
static std::map<UInt32,IORegistryEntry*> handles;
static IORegistryEntry *FindPHandle(UInt32 h){auto it=handles.find(h);return it==handles.end()?nullptr:it->second;}
static IORegistryEntry *IODTFindInterruptParent(IORegistryEntry *p,UInt32){return p->parent;}
static void IODTGetICellCounts(IORegistryEntry *p,UInt32 *i,UInt32 *a){
 if(!p)throw std::runtime_error("null parent");
 auto d=p->getProperty(gIODTInterruptCellKey);*i=d&&d->length==4?*static_cast<UInt32*>(d->data):1;
 d=p->getProperty(gIODTAddressCellKey);*a=d&&d->length==4?*static_cast<UInt32*>(d->data):0;
}
static const OSSymbol controllerName={"IOInterruptController00000064"};
static const OSSymbol *IODTInterruptControllerName(IORegistryEntry*){return &controllerName;}
'''
tests=r'''
static void success(IORegistryEntry *node,UInt32 *input,UInt32 consumed,const std::vector<UInt32>& expected){
 for(bool original:{true,false}){
  reads=0;OSData *spec=nullptr;const OSSymbol *controller=nullptr;
  auto n=original?OriginalIODTMapOneInterrupt(node,input,0,&spec,&controller):IODTMapOneInterrupt(node,input,0,&spec,&controller);
  assert(n==consumed && spec && controller==&controllerName && spec->length==expected.size()*4);
  assert(std::memcmp(spec->data,expected.data(),spec->length)==0);delete spec;
 }
}
int main(){
 OSData ints={0,0,4};UInt32 input[3]={0,0,4};
 IORegistryEntry cpus={"cpus",{},nullptr},cpu={"cpu0",{{"interrupts",&ints}},&cpus};
 bool repeated=false;OSData *out=nullptr;const OSSymbol *controller=nullptr;reads=0;
 try{OriginalIODTMapOneInterrupt(&cpu,input,0,&out,&controller);}catch(const std::runtime_error& e){repeated=std::string(e.what())=="repeated parent";}
 assert(repeated && !out && !controller);
 reads=0;assert(IODTMapOneInterrupt(&cpu,input,0,&out,&controller)==0 && reads<10 && !out && !controller);
 assert(cpu.parent==&cpus && cpu.props.at("interrupts")==&ints && std::memcmp(input,ints.data,12)==0);
 cpu.parent=nullptr;reads=0;
 assert(IODTMapOneInterrupt(&cpu,input,0,&out,&controller)==0 && reads==0 && !out && !controller);
 OSData marker={},three={3},zero={0},one={1};
 IORegistryEntry intc={"intc",{{"interrupt-controller",&marker},{"#interrupt-cells",&three},{"#address-cells",&zero}},nullptr};
 cpu.parent=&intc;success(&cpu,input,3,{0,0,4});
 OSData mapping={7,100,9,10,11},mask={0xff};
 IORegistryEntry bridge={"bridge",{{"interrupt-map",&mapping},{"#interrupt-cells",&one}},nullptr};
 cpu.parent=&bridge;handles[100]=&intc;UInt32 irq=7;success(&cpu,&irq,1,{9,10,11});
 bridge.props["interrupt-map-mask"]=&mask;irq=0x107;success(&cpu,&irq,1,{9,10,11});
 irq=8;reads=0;assert(IODTMapOneInterrupt(&cpu,&irq,0,&out,&controller)==0 && !out && !controller);
 // 映射表指向另一个无路由父节点时，同样返回失败而非重复节点。
 handles[100]=&cpus;bridge.props.erase("interrupt-map-mask");irq=7;reads=0;
 assert(IODTMapOneInterrupt(&cpu,&irq,0,&out,&controller)==0 && reads<20 && !out && !controller);
 puts("PASS actual IODTMapOneInterrupt: photographed cpu0/cpus loop reproduced; invalid and null parents return failure; direct, bridge and masked valid mappings preserved");
}
'''
with tempfile.TemporaryDirectory(prefix='iodt-map-failure-') as directory:
    r=Path(directory);fixture=r/'fixture.cpp'
    suffix='\nIOReturn\nIODTGetInterruptOptions'
    fixture.write_text(original+suffix,encoding='utf-8')
    assert m.fix_meizu_iodt_map_failure(fixture)
    patched=fixture.read_text(encoding='utf-8').removesuffix(suffix)
    assert not m.fix_meizu_iodt_map_failure(fixture)
    source=r/'model.cpp';binary=r/'model'
    source.write_text(prefix+original.replace('IODTMapOneInterrupt(', 'OriginalIODTMapOneInterrupt(',1)+patched+tests,encoding='utf-8')
    subprocess.run(['c++','-std=c++17','-Wall','-Wextra','-Werror','-Wno-unused-function','-Wno-unused-parameter','-g','-fsanitize=address,undefined',str(source),'-o',str(binary)],check=True)
    subprocess.run([str(binary)],check=True,timeout=8)
