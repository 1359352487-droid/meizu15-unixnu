"""核对CI实际源码新增匹配/CPU标记不改变原函数。"""
from pathlib import Path
import sys,hashlib,json,importlib.util,re
project=Path(__file__).resolve().parents[2]
guard=project/'scripts/ci/apply_nonapple_guards.py'
if not guard.is_file():guard=Path(__file__).with_name('apply_nonapple_guards.py')
spec=importlib.util.spec_from_file_location('matching_guards',guard);m=importlib.util.module_from_spec(spec);spec.loader.exec_module(m)
root=sys.argv[1]
references=[('iokit/Kernel/IOStartIOKit.cpp', 'void\nStartIOKitMatching(void)\n{\n', '\nvoid\nIORegistrySetOSBuildVersion', 'c83465ca71e772c27fcbb1793a23551be8e28b6b8f0ecd6ed82301f74e84966a'), ('iokit/Kernel/IOPlatformExpert.cpp', 'bool\nIOPlatformExpertDevice::startIOServiceMatching(void)\n{\n', '\nIOWorkLoop *\nIOPlatformExpertDevice::getWorkLoop', '05bb8aa1d9d846a66cc105af23aa8b59be11780a94e78ddc999a710d444ce0fd'), ('iokit/Kernel/GenericARMPE.cpp', 'bool\nGenericARMPE::start(IOService * provider)\n{\n', '\n/*\n * The time of day.', '260a99670c3f27c8cd77e8f466f26e847000e19680b1c8aec51e157b630f05b5'), ('iokit/Kernel/GenericARMPE.cpp', 'bool\nGenericARMCPU::start(IOService * provider)\n{\n', '\n/*\n * The boot processor:', '17022c07f103a4e2b55eed696e26936b8095b67708081df672f928fc7eb70158'), ('iokit/Kernel/GenericARMPE.cpp', 'void\nGenericARMCPU::run(void)\n{\n', '\n/* On the processor itself, with its interrupts off', 'd2773890267af66ff235866051428f4f42ee5d770555ac6fe63a19770c900364'), ('iokit/Kernel/GenericARMPE.cpp', 'void\nGenericARMCPU::initCPU(bool boot)\n{\n', '\n/* On the processor itself, at the end', 'e5f477f7dd29448ce6d8aa70d43e3fc52db78edb422f3797cd603f92d668bed7')]
for path,signature,closing,expected in references:
    text=m.find(root,path).read_text(encoding='utf-8')
    start=text.index(signature);end=text.index(closing,start);body=text[start:end]
    clean=''.join(line for line in body.splitlines(True) if not re.fullmatch(r'[ \t]*loader_checkpoint\((?:49[5-9]|5[0-2][0-9])\);\n',line))
    assert hashlib.sha256(clean.encode()).hexdigest()==expected,path
    assert body!=clean,path
generic=m.find(root,'iokit/Kernel/GenericARMPE.cpp').read_text(encoding='utf-8')
assert all(line not in generic for line in m.MEIZU_MINI_STARTS)
assert generic.count('loader_checkpoint(515);')==2 and generic.count('loader_checkpoint(516);')==2
print('PASS actual native matching markers: remove stages495-529 restores native matching/platform/CPU functions exactly; startup errors, counts, delayed cores and Mini removal preserved')
