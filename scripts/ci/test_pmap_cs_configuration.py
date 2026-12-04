"""用固定版本真实签名配置函数检查适配器共享状态和非零返回值。"""
from pathlib import Path
import hashlib,importlib.util,subprocess,sys,tempfile,re

repo=Path(sys.argv[1]).resolve()
spec=importlib.util.spec_from_file_location('restore',repo/'scripts/ci/restore_pmap_cs_configuration.py')
m=importlib.util.module_from_spec(spec);spec.loader.exec_module(m)
source=(repo/'scripts/ci/fixtures/20h392-kern_codesigning.c').read_text(encoding='utf-8')
header=(repo/'scripts/ci/fixtures/20h392-pmap.h').read_text(encoding='utf-8')
prototype=re.findall(r'extern int pmap_cs_configuration\(void\);',header)
assert len(prototype)==1
assert hashlib.sha256(source.encode()).hexdigest()==m.SOURCE_SHA256
start=source.index('void\ncode_signing_configuration(')
end=source.index('\n#pragma mark Developer Mode',start)
function=source[start:end]
prefix=r'''
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <string.h>
#include <assert.h>
#include <stdio.h>
#include <stdatomic.h>
typedef uint32_t code_signing_monitor_type_t;
typedef uint32_t code_signing_config_t;
enum{CS_MONITOR_TYPE_NONE=0,CS_MONITOR_TYPE_PPL=1};
enum{CS_CONFIG_UNRESTRICTED_DEBUGGING=1,CS_CONFIG_ALLOW_ANY_SIGNATURE=2,CS_CONFIG_ENFORCEMENT_DISABLED=4,CS_CONFIG_GET_OUT_OF_MY_WAY=8,CS_CONFIG_CSM_ENABLED=1u<<31};
static _Atomic bool cs_config_set;
static _Atomic code_signing_monitor_type_t cs_monitor;
static _Atomic code_signing_config_t cs_config;
#define os_atomic_load(p,o) atomic_load_explicit(p,memory_order_##o)
#define os_atomic_store(p,v,o) atomic_store_explicit(p,v,memory_order_##o)
static int input_mask;
static unsigned parses;
static bool __attribute__((unused)) PE_parse_boot_argn(const char *name,void *out,size_t n){
 assert(n==sizeof(int));parses++;
 if(!strcmp(name,"amfi")){memcpy(out,&input_mask,n);return true;}return false;
}
'''
tests=r'''
int main(void){
 for(unsigned mask=0;mask<256;mask++){
  cs_config_set=false;cs_monitor=0;cs_config=0;input_mask=mask;parses=0;
  code_signing_config_t direct=0xffffffffu;code_signing_monitor_type_t monitor=0xffffffffu;
  code_signing_configuration(&monitor,&direct);
  unsigned before=parses;
  assert((uint32_t)pmap_cs_configuration()==direct && cs_config==direct && monitor==0);
  assert(parses==before && cs_config_set);
  input_mask=~input_mask;assert((uint32_t)pmap_cs_configuration()==direct && parses==before);
  // 无论谁先查询，均通过同一公开接口初始化状态。
  cs_config_set=false;cs_config=0;input_mask=mask;parses=0;
  code_signing_config_t first=pmap_cs_configuration();before=parses;
  direct=0xffffffffu;code_signing_configuration(NULL,&direct);
  assert(first==direct && parses==before);
 }
 // 检查高位及非零值透传，不把现有缓存状态覆盖为常量0。
 const uint32_t configurations[]={1,2,4,8,0x80000000u,0xffffffffu,0x12345678u};
 for(unsigned i=0;i<sizeof(configurations)/sizeof(configurations[0]);i++){
  cs_config_set=true;cs_monitor=0x55;cs_config=configurations[i];parses=0;
  assert((uint32_t)pmap_cs_configuration()==configurations[i] && cs_config==configurations[i] && cs_monitor==0x55 && parses==0);
 }
 puts("PASS real signing configuration: shared initialization/cache, public query equivalence, nonzero/high bits preserved, no policy mutation");
}
'''
with tempfile.TemporaryDirectory(prefix='pmap-cs-query-') as directory:
    r=Path(directory);target=r/'bsd/kern';target.mkdir(parents=True)
    fixture=target/'kern_codesigning.c';fixture.write_text(source,encoding='utf-8')
    assert m.restore(r);once=fixture.read_text(encoding='utf-8');assert not m.restore(r)
    assert once.removesuffix(m.ADAPTER)==source
    for development in (0,1):
        p=r/f'model{development}.c';binary=r/f'model{development}'
        p.write_text(prefix+'\n'+prototype[0]+'\n'+function+m.ADAPTER+tests,encoding='utf-8')
        subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-Wno-unknown-pragmas','-g','-fsanitize=address,undefined',f'-DDEVELOPMENT={development}','-DDEBUG=0','-DCODE_SIGNING_MONITOR=0','-DPMAP_CS_PPL_MONITOR=0',str(p),'-o',str(binary)],check=True)
        subprocess.run([str(binary)],check=True,timeout=8)
