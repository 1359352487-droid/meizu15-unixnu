"""记录实际仓库提交、关键补丁源码及可选链接成品；只读取明确的构建输入。"""
from pathlib import Path
from datetime import datetime,timezone
import argparse,subprocess,hashlib,json,re,struct

SOURCE_PATHS=(
 'bsd/kern/bsd_init.c','bsd/vfs/vfs_subr.c','bsd/vfs/vfs_init.c',
 'bsd/kern/kern_exec.c','bsd/dev/arm/systemcalls.c',
 'osfmk/kern/exception.c',
 'osfmk/arm64/rpm_glink_layout.c','osfmk/arm64/rpm_glink_layout.h','osfmk/conf/files.arm64',
 'osfmk/arm64/rpm_glink_frame.c','osfmk/arm64/rpm_glink_frame.h',
 'osfmk/arm64/rpm_version_once.c','osfmk/arm64/rpm_version_once.h',
 'osfmk/arm64/rpm_rx_scan.c','osfmk/arm64/rpm_rx_scan.h',
 'osfmk/arm64/rpm_version_rx_scan.c','osfmk/arm64/rpm_version_rx_scan.h',
 'osfmk/arm64/rpm_open_ack2.c','osfmk/arm64/rpm_open_ack2.h',
 'osfmk/arm64/rpm_post_ack_scan.c','osfmk/arm64/rpm_post_ack_scan.h',
 'osfmk/arm64/rpm_local_open2.c','osfmk/arm64/rpm_local_open2.h',
 'osfmk/arm64/rpm_v0_ldob4.c','osfmk/arm64/rpm_v0_ldob4.h',
 'osfmk/arm64/emmc_sdcc1_snapshot.c','osfmk/arm64/emmc_sdcc1_snapshot.h',
 'osfmk/arm64/emmc_sdcc1_clock.c','osfmk/arm64/emmc_sdcc1_clock.h',
 'osfmk/arm64/emmc_sdcc1_cmd.c','osfmk/arm64/emmc_sdcc1_cmd.h',
 'bsd/dev/arm/cons.c','bsd/dev/arm/km.c',
 'bsd/miscfs/devfs/devfs_vfsops.c','bsd/miscfs/mockfs/mockfs_vfsops.c',
 'iokit/Kernel/IODeviceTreeSupport.cpp','iokit/bsddev/IOKitBSDInit.cpp',
 'iokit/Kernel/IOStartIOKit.cpp','iokit/Kernel/GenericARMPE.cpp','iokit/Kernel/IOPlatformExpert.cpp',
 'osfmk/arm64/gic_v3_irq.c','osfmk/arm64/loader_return.c','osfmk/kern/startup.c',
 'osfmk/arm64/cpu.c','osfmk/arm64/arm_vm_init.c','pexpert/arm/pe_init.c',
 'osfmk/mach/arm/vm_param.h','pexpert/pexpert/arm64/board_config.h',
 'config/MASTER','config/MASTER.arm64.bcm2837',
)
PROJECT_PATHS=(
 'scripts/ci/apply_nonapple_guards.py','scripts/ci/disable_pan.py',
 'scripts/ci/install_sdm660_shim.py','.github/workflows/build-meizu15-xnu-hakios-v2.yml',
 'inputs/meizu15-8plus.adt','inputs/launchd.macho',
 'kernel/storage/emmc/rpm_glink_layout.c','kernel/storage/emmc/rpm_glink_layout.h',
 'kernel/storage/emmc/rpm_glink_frame.c','kernel/storage/emmc/rpm_glink_frame.h',
 'kernel/storage/emmc/rpm_version_once.c','kernel/storage/emmc/rpm_version_once.h',
 'kernel/storage/emmc/rpm_rx_scan.c','kernel/storage/emmc/rpm_rx_scan.h',
 'kernel/storage/emmc/rpm_version_rx_scan.c','kernel/storage/emmc/rpm_version_rx_scan.h',
 'kernel/storage/emmc/rpm_open_ack2.c','kernel/storage/emmc/rpm_open_ack2.h',
 'kernel/storage/emmc/rpm_post_ack_scan.c','kernel/storage/emmc/rpm_post_ack_scan.h',
 'kernel/storage/emmc/rpm_local_open2.c','kernel/storage/emmc/rpm_local_open2.h',
 'kernel/storage/emmc/rpm_v0_ldob4.c','kernel/storage/emmc/rpm_v0_ldob4.h',
 'kernel/storage/emmc/emmc_sdcc1_snapshot.c','kernel/storage/emmc/emmc_sdcc1_snapshot.h',
 'kernel/storage/emmc/emmc_sdcc1_clock.c','kernel/storage/emmc/emmc_sdcc1_clock.h',
 'kernel/storage/emmc/emmc_sdcc1_cmd.c','kernel/storage/emmc/emmc_sdcc1_cmd.h',
 'tests/emmc/test_emmc_sdcc1_clock.c','tests/emmc/test_emmc_sdcc1_cmd.c','tools/emmc/test_emmc_command572_probe.py',
 'tests/emmc/test_emmc_sdcc1_snapshot.c','tools/emmc/test_emmc_sdcc1_snapshot_probe.py',
 'tests/diagnostics/test_rpm_v0_ldob4.c','tools/diagnostics/test_rpm_v0_ldob4_probe.py',
 'tests/diagnostics/test_rpm_local_open2.c','tools/diagnostics/test_rpm_local_open2_probe.py',
 'tests/diagnostics/test_rpm_post_ack_scan.c','tools/diagnostics/test_rpm_post_ack_scan_probe.py',
 'tests/diagnostics/test_rpm_open_ack2.c','tools/diagnostics/test_rpm_open_ack2_probe.py',
 'tests/diagnostics/test_rpm_version_rx_scan.c','tools/diagnostics/test_rpm_version_rx_scan_probe.py',
 'tests/diagnostics/test_rpm_rx_scan.c','tools/diagnostics/test_rpm_rx_scan_probe.py',
 'tools/diagnostics/test_rpm_version_probe.py','tests/diagnostics/test_rpm_version_once.c',
 'tools/diagnostics/test_rpm_index_probe.py','tests/fixtures/meizu15-rpm-toc-used-prefix128.bin',
)
def sha(path):return hashlib.sha256(path.read_bytes()).hexdigest()
def git_identity(root):
    root=Path(root).resolve()
    top=subprocess.check_output(['git','-C',str(root),'rev-parse','--show-toplevel'],text=True,encoding='utf-8').strip()
    assert Path(top).resolve()==root,'指定目录不是该仓库的顶层，拒绝误记父仓库提交'
    commit=subprocess.check_output(['git','-C',str(root),'rev-parse','--verify','HEAD'],text=True,encoding='utf-8').strip()
    assert re.fullmatch('[0-9a-f]{40}|[0-9a-f]{64}',commit)
    return {'commit':commit}
def hashes(root,paths):
    result={}
    for relative in paths:
        path=Path(root)/relative
        if path.is_file():result[relative]={'bytes':path.stat().st_size,'sha256':sha(path)}
        else:result[relative]={'present':False}
    return result
def record(project,hakios,source,phase,kernel=None):
    assert phase in ('before-build','after-build')
    project,hakios,source=[Path(x).resolve() for x in (project,hakios,source)]
    assert (source/'bsd/kern/bsd_init.c').is_file(),'XNU源码目录不完整'
    result={'schema_version':1,'phase':phase,'recorded_at_UTC':datetime.now(timezone.utc).isoformat(timespec='seconds'),
            'project':git_identity(project),'hakios':git_identity(hakios),'apple_xnu':git_identity(source),
            'patched_sources':hashes(source,SOURCE_PATHS),'project_inputs':hashes(project,PROJECT_PATHS),
            'linked_kernel':None,'hardware_boot_verified':False,
            'scope':'只记录列明的关键输入；不证明整个源码树一致、构建可复现或硬件通过。仓库提交和补丁后内容哈希须分别核对。'}
    if kernel is not None:
        kernel=Path(kernel).resolve();assert kernel.is_file()
        assert not any(x.endswith('.dSYM') for x in kernel.parts)
        raw=kernel.read_bytes()
        assert len(raw)>=32 and raw[:4]==bytes.fromhex('cffaedfe') and struct.unpack_from('<I',raw,4)[0]==0x0100000c
        assert struct.unpack_from('<I',raw,12)[0]==2,'必须为MH_EXECUTE链接成品'
        count,size=struct.unpack_from('<II',raw,16);end_commands=32+size
        assert end_commands<=len(raw)
        at=32;has_text=False
        for _ in range(count):
            assert at+8<=end_commands
            kind,length=struct.unpack_from('<II',raw,at)
            assert length>=8 and at+length<=end_commands
            if kind==25:
                assert length>=72
                name=raw[at+8:at+24].rstrip(b'\0')
                va,span,offset,file_size=struct.unpack_from('<QQQQ',raw,at+24)
                assert file_size<=span and offset+file_size<=len(raw)
                if name==b'__TEXT':has_text=True
            at+=length
        assert at==end_commands and has_text,'Mach-O段表无效'
        start=raw.find(b'Darwin Kernel Version ');assert start>=0,'内核成品缺少版本标识'
        end=raw.find(b'\0',start,start+512);assert end>start
        result['linked_kernel']={'filename':kernel.name,'bytes':len(raw),'sha256':hashlib.sha256(raw).hexdigest(),
                                 'version':raw[start:end].decode('ascii')}
    return result
def discover_source(hakios):
    parent=Path(hakios)/'xnu-src'
    roots=[p for p in parent.glob('xnu-*') if p.is_dir() and (p/'bsd/kern/bsd_init.c').is_file()]
    assert len(roots)==1, 'XNU源码目录不唯一，必须明确指定--xnu-root'
    return roots[0]
def discover_kernel(source):
    paths=[p for p in Path(source).rglob('mach.development.bcm2837') if p.is_file() and not any(x.endswith('.dSYM') for x in p.parts)]
    assert len(paths)<=1,'链接内核候选不唯一，必须明确指定--kernel'
    return paths[0] if paths else None
if __name__=='__main__':
    parser=argparse.ArgumentParser()
    parser.add_argument('--project-root',required=True);parser.add_argument('--hakios-root',required=True)
    parser.add_argument('--xnu-root');parser.add_argument('--phase',choices=['before-build','after-build'],required=True)
    parser.add_argument('--kernel');parser.add_argument('--discover-kernel',action='store_true');parser.add_argument('--output',required=True)
    a=parser.parse_args();source=Path(a.xnu_root) if a.xnu_root else discover_source(a.hakios_root)
    assert not(a.kernel and a.discover_kernel)
    kernel=Path(a.kernel) if a.kernel else discover_kernel(source) if a.discover_kernel else None
    result=record(a.project_root,a.hakios_root,source,a.phase,kernel)
    p=Path(a.output);p.parent.mkdir(parents=True,exist_ok=True);p.write_text(json.dumps(result,ensure_ascii=False,indent=2)+'\n',encoding='utf-8')
    print(json.dumps({'phase':a.phase,'project_commit':result['project']['commit'],'hakios_commit':result['hakios']['commit'],'apple_xnu_commit':result['apple_xnu']['commit'],'kernel_sha256':(result['linked_kernel'] or {}).get('sha256')},ensure_ascii=False))
