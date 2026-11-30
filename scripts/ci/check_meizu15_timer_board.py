"""Independently decode this board's timer tuple with dtc/libfdt tools."""
from pathlib import Path
import argparse
import hashlib
import json
import re
import subprocess
import tempfile

parser=argparse.ArgumentParser()
parser.add_argument('--root',default='.')
args=parser.parse_args()
root=Path(args.root).resolve()
facts=json.loads((root/'docs/evidence/meizu15-timer-routing.json').read_text(encoding='utf-8'))
dtb=root/facts['fdt_path']
assert hashlib.sha256(dtb.read_bytes()).hexdigest()==facts['fdt_sha256']

def prop(path,name,kind='x',optional=False):
    result=subprocess.run(['fdtget','-t',kind,str(dtb),path,name],text=True,capture_output=True)
    if optional and result.returncode:return None
    result.check_returncode()
    if kind=='x':return [int(x,16) for x in result.stdout.split()]
    return result.stdout.strip()

with tempfile.TemporaryDirectory(prefix='meizu-dtb-') as directory:
    subprocess.run(['dtc','-I','dtb','-O','dts','-o',str(Path(directory)/'board.dts'),str(dtb)],check=True,capture_output=True)
assert prop('/', 'model','s')==facts['root_model']
assert prop(facts['timer_path'],'compatible','s')=='arm,armv8-timer'
interrupts=prop(facts['timer_path'],'interrupts')
assert interrupts==facts['timer_interrupt_cells'] and len(interrupts)==12
assert prop(facts['timer_path'],'clock-frequency')==[19200000]
parent=facts['timer_path']
while True:
    handle=prop(parent,'interrupt-parent',optional=True)
    if handle is not None:break
    assert parent!='/'
    parent=parent.rsplit('/',1)[0] or '/'
assert handle==[facts['interrupt_parent_phandle']]
gic=facts['gic_path']
assert prop(gic,'compatible','s')=='arm,gic-v3'
assert prop(gic,'#interrupt-cells')==[3]
assert prop(gic,'phandle')==handle
index=facts['virtual_timer_tuple_index']
tuple_=interrupts[3*index:3*index+3]
assert tuple_[0]==1 and 0<=tuple_[1]<16
intid=16+tuple_[1]
assert intid==facts['virtual_timer_intid']==19
header=root/'kernel/sdm660/sdm660_irq_config.h'
if header.exists():
    text=header.read_text(encoding='utf-8')
    value=re.findall(r'^#define\s+SDM660_EL1_VTIMER_INTID\s+(\d+)\s*$',text,re.M)
    assert len(value)==1 and int(value[0])==intid
print(json.dumps({'fdt_sha256':facts['fdt_sha256'],'independent_dtc_decode':True,
                  'virtual_tuple':tuple_,'ppi_offset':tuple_[1],'intid':intid,
                  'clock_hz':19200000,'board_header_checked':header.exists(),
                  'hardware_fix_verified':False}))
