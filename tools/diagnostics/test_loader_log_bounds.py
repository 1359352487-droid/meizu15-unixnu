"""执行CI真实格式化函数；仅将ARM缓存维护指令替换为主机可观察空操作。"""
from pathlib import Path
import sys,importlib.util,re,tempfile,subprocess,os
project=Path(__file__).resolve().parents[2];guard=project/'scripts/ci/apply_nonapple_guards.py'
if not guard.is_file():guard=Path(__file__).with_name('apply_nonapple_guards.py')
spec=importlib.util.spec_from_file_location('log_guards',guard);m=importlib.util.module_from_spec(spec);spec.loader.exec_module(m)
text=m.find(sys.argv[1],'osfmk/arm64/loader_return.c').read_text(encoding='utf-8')
assert m.LOADER_HELPER in text and m.MEIZU_LOG_HELPER_PREVIOUS not in text
def function(source):
    start=source.index('void\nloader_log_number(const char *prefix, uint64_t n)\n{\n');end=source.index('\n}\n',start)+3
    return source[start:end]
actual=function(text);previous=function(m.MEIZU_LOG_HELPER_PREVIOUS)
assert 'char line[42];' in actual and 'while (p < 20 && prefix[p] != 0)' in actual
def host(source):
    stripped,count=re.subn(r'^\t__asm__ volatile .*?;\n','\tcache_calls++;\n',source,flags=re.M)
    assert count==3
    return stripped
header=r'''
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <assert.h>
#include <string.h>
#include <stdlib.h>
#include <inttypes.h>
static char captured[64];static unsigned line_calls,cache_calls;
static void loader_log_line(const char *line)
{assert(strlen(line)<sizeof(captured));strcpy(captured,line);++line_calls;}
'''
main=r'''
int main(void)
{
 const uint64_t values[]={0,1,9,10,99,100,UINT32_MAX,UINT64_MAX,0xfffffff007834614ULL};
 for(unsigned length=0;length<=64;++length)for(unsigned v=0;v<sizeof(values)/sizeof(values[0]);++v){
  char prefix[65],expected[64];for(unsigned i=0;i<length;++i)prefix[i]=(char)('a'+i%26);prefix[length]=0;
  int count=snprintf(expected,sizeof(expected),"%.*s%" PRIu64 "\n",length<20?(int)length:20,prefix,values[v]);
  assert(count>=0 && (size_t)count<sizeof(expected));line_calls=cache_calls=0;
  loader_log_number(prefix,values[v]);assert(!strcmp(captured,expected) && line_calls==1 && cache_calls==3);
 }
 /* 正好20字节且无NUL，长度门控必须在读取第21字节之前生效。 */
 char *exact=malloc(20);assert(exact);memset(exact,'x',20);
 loader_log_number(exact,UINT64_MAX);assert(strlen(captured)==41);free(exact);
 const char *diagnostic[]={"init exec errno ","user pid ","user syscall ","user pc ","user x0 ","user x1 ","user x2 ","user errno ","user rval0 ","last cp "};
 for(unsigned i=0;i<sizeof(diagnostic)/sizeof(diagnostic[0]);++i){char expected[64];
  snprintf(expected,sizeof(expected),"%s%" PRIu64 "\n",diagnostic[i],UINT64_MAX);
  loader_log_number(diagnostic[i],UINT64_MAX);assert(!strcmp(captured,expected));
 }
 return 0;
}
'''
old_overflow='int main(void){loader_log_number("init exec errno ",UINT64_MAX);return 0;}\n'
old_read='int main(void){char *p=malloc(20);assert(p);memset(p,\'x\',20);loader_log_number(p,0);free(p);return 0;}\n'
env=dict(os.environ);env['ASAN_OPTIONS']='detect_leaks=0:halt_on_error=1'
with tempfile.TemporaryDirectory(prefix='meizu-log-bounds-') as folder:
    folder=Path(folder)
    for name,source,tail,expected in [('fixed',actual,main,None),('legacy-stack',previous,old_overflow,'stack-buffer-overflow'),('legacy-read',previous,old_read,'heap-buffer-overflow')]:
        path=folder/(name+'.c');exe=folder/name;path.write_text(header+host(source)+tail,encoding='utf-8')
        subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-g','-O1','-fsanitize=address,undefined',str(path),'-o',str(exe)],check=True,timeout=60)
        result=subprocess.run([str(exe)],capture_output=True,text=True,timeout=30,env=env)
        if expected:assert result.returncode!=0 and expected in result.stderr,(name,result.stderr[-1000:])
        else:assert result.returncode==0,(result.stdout,result.stderr)
        print('PASS actual loader log bounds:',name,expected or 'exact formatting and cache calls retained')
print('PASS actual loader logger: max20 prefix plus uint64 plus newline/NUL fits42; prefix cap before read; old stack/read overflow reproduced; fixed formatter sanitizer verified')
