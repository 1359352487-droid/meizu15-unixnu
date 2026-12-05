"""核对CI实际补丁后的冷启动所有权、原生函数保持及Mini调用移除。"""
from pathlib import Path
import sys,hashlib,importlib.util,re,json
project=Path(__file__).resolve().parents[2]
if not (project/'scripts/ci/apply_nonapple_guards.py').is_file():
    project=Path(__file__).resolve().parent
    guard=project/'apply_nonapple_guards.py'
else:guard=project/'scripts/ci/apply_nonapple_guards.py'
spec=importlib.util.spec_from_file_location('meizu_guards',guard);m=importlib.util.module_from_spec(spec);spec.loader.exec_module(m)
root=sys.argv[1]
startup=m.find(root,'osfmk/kern/startup.c').read_text(encoding='utf-8')
assert m.MEIZU_NATIVE_IOKIT_STARTUP in startup and m.MEIZU_NATIVE_IOKIT_LOCKDOWN in startup
assert m.PE_IOKIT_NEW not in startup
assert startup.count('\tPE_init_iokit();\n')==1 and startup.count('\tPE_lockdown_iokit();\n')==1
assert '\tIOLibInit();\n' not in startup and '\tOSlibkernInit();\n' not in startup
assert '\tmeizu_init_device_tree_registry();\n' not in startup
assert startup.index('\tmachine_lockdown();\n')<startup.index(m.MEIZU_NATIVE_IOKIT_LOCKDOWN)
io=m.find(root,'iokit/Kernel/IOStartIOKit.cpp').read_text(encoding='utf-8')
at=io.index('void\nInitIOKit(void *dtTop)\n{\n');end=io.index('\nvoid\nConfigureIOKit(void)',at)
body=io[at:end]
for number in range(485,494):assert body.count('loader_checkpoint(%d);' % number)==1
clean=re.sub(r'^\tloader_checkpoint\((?:48[5-9]|49[0-3])\);\n','',body,flags=re.M)
expected='c01386167978c32a66ccf182e3f8a58ef6f486ae34750f349651c17fbd7f6e59'
assert hashlib.sha256(clean.encode()).hexdigest()==expected
assert clean.count('\tIOLibInit();\n')==1 and clean.count('\tOSlibkernInit();\n')==1
generic=m.find(root,'iokit/Kernel/GenericARMPE.cpp').read_text(encoding='utf-8')
assert all(line not in generic for line in m.MEIZU_MINI_STARTS)
generic=''.join(line for line in generic.splitlines(True) if not re.fullmatch(r'[ \t]*loader_checkpoint\((?:49[5-9]|5[0-2][0-9])\);\n',line) and line!='extern "C" void loader_checkpoint(uint64_t);\n')
assert hashlib.sha256(generic.encode()).hexdigest()=='8794042c6e6b3663cc14ab86adba470bfdcbbe01f0621718eb1d2329260f5497'
assert 'registerService();' in generic and 'ml_processor_register' in generic and 'processor_start' in generic
print('PASS actual native IOKit restoration: one cold runtime/DT owner, matching after lockdown, native InitIOKit unchanged except markers, only Mini startup calls removed; no runtime proof')
