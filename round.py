#!/usr/bin/env python3
"""Meizu 15 local build and retention. No phone operations."""
import argparse, fcntl, json, hashlib, lzma, os, re, shutil, subprocess, tempfile, time
from pathlib import Path

BASE = Path(os.environ.get('MEIZU_ROUND_BASE', Path(__file__).resolve().parent)).resolve()
WORK, OUT = BASE/'work', BASE/'outputs'
def locate_tools():
    configured = os.environ.get('MEIZU_TOOLS_DIR')
    if configured:
        return Path(configured).resolve()
    for parent in (BASE, *BASE.parents):
        candidate = parent/'2026-12-11/ji/work'
        if (candidate/'edk2-msm').is_dir() and (candidate/'hakios-xnu-kernel').is_dir():
            return candidate.resolve()
    raise RuntimeError('set MEIZU_TOOLS_DIR to the local XNU/EDK2 toolchain directory')

TOOLS = locate_tools()
SRC = BASE if (BASE/'.git').exists() else TOOLS/'Meizu15-mac-handoff-20261211/source/meizu15-unixnu'
EDK = TOOLS/'edk2-msm'
PLATFORM = Path('Platform/Meizu/sdm660')
ESP = EDK/PLATFORM/'payload/unixnu-esp.img'
XNU = TOOLS/'hakios-xnu-kernel/xnu-src/xnu-8796.121.2'
KERNEL = XNU/'BUILD/obj/DEVELOPMENT_ARM64_BCM2837/mach.development.bcm2837'
FILES = [Path('DarwinBootPkg/Driver/DarwinBoot.c')] + [
    PLATFORM/'Meizu15Launcher'/('Meizu15Launcher.'+ext) for ext in ('c','inf')]
STATE = OUT/'retention.json'

def check(ok, msg):
    if not ok:
        raise RuntimeError(str(msg))

def sha(p):
    return hashlib.sha256(p.read_bytes()).hexdigest()

def sanitize_text(text):
    for user in {Path.home().name, os.environ.get('USER'), os.environ.get('LOGNAME')}:
        if user:
            text=re.sub(r'(?<![A-Za-z0-9_])'+re.escape(user)+r'(?![A-Za-z0-9_])',
                        '[LOCAL_USER]', text, flags=re.IGNORECASE)
    text=re.sub(r'(?<![A-Za-z0-9])(?:[A-Za-z0-9]{12}|[A-Z0-9]{13})(?![A-Za-z0-9])','[REDACTED_DEVICE_ID]',text)
    text=re.sub(r'/(?:Users|Volumes|(?:private/)?var/folders|tmp)/[^\s"\'<>)]*','[LOCAL_PATH]',text)
    text=re.sub(r'(?i)(?<![A-Za-z0-9])[A-Z]:\\[^\s"<>]+','[LOCAL_PATH]',text)
    return text

def save(state):
    with tempfile.NamedTemporaryFile(mode='w', dir=OUT, delete=False) as f:
        json.dump(state, f, indent=2, sort_keys=True)
    os.replace(f.name, STATE)

def inventory():
    if STATE.exists():
        return json.loads(STATE.read_text())
    note = (OUT/'魅族15-597接续记录.md').read_text()
    images = {}
    for n in range(597,623):
        p, = OUT.glob('boot-meizu15-payload-%d-*.img'%n)
        h = sha(p)
        check(h in note and h not in images.values(), p)
        images[p.name] = h
    return dict(images=images, passed=[619,622])

def safe(p):
    check(p.resolve() == p and not p.is_symlink() and not p.is_mount(), p)

def clean(state, apply, historic=False, fresh=None):
    images = {}
    for name,h in state['images'].items():
        m = re.fullmatch(r'boot-meizu15-payload-(\d+)-(?:pio-return|lba[01]|extcsd|snapshot)\.img', name)
        check(m,name)
        p = OUT/name
        safe(p)
        if p.exists():
            check(p.is_file() and sha(p)==h,p)
            images[int(m[1])] = p
    latest = max(int(k.split('-')[3]) for k in state['images'])
    keep = {latest,max(i for i in state['passed'] if i < latest)}
    check(keep <= images.keys(),keep)
    print('保留镜像',sorted(keep))
    targets = [p for n,p in images.items() if n not in keep]
    if historic and not state.get('history_cleaned'):
        for n,p in images.items():
            if not 597 <= n <= 622: continue
            tag = p.stem[len('boot-meizu15-payload-'):]
            for d in WORK.glob('round%d.??????'%n):
                safe(d)
                if not all((d/r.name).is_file() and sha(d/r.name)==sha(EDK/r) for r in FILES):
                    print('保留未核对的备份',d)
                    continue
                b, = d.glob('build-'+tag+'.??????')
                safe(b)
                allowed = [d/r.name for r in FILES]+[d/'start',d/('kernel-'+tag+'.macho.lzma'),
                           b/'kernel-build-start', b/'launcher.log', b/'firmware.log']
                if n == 597: allowed.append(d/'test-pio')
                targets.extend(x for x in allowed if x.is_file())
                targets.extend(x for x in b.iterdir() if x.is_dir() and
                               (x.name in ('launcher','firmware') or x.name.startswith('esp-mount.'))
                               and not any(x.iterdir()))
                if all(x in targets for x in b.iterdir()): targets.append(b)
        for p in WORK.iterdir():
            if re.fullmatch(r'(?:test60[0-9]|test61[0-8](?:_issue|_snapshot)?|check60[34])',p.name) and p.is_file():
                if p.read_bytes()[:4]==bytes.fromhex('cffaedfe'): targets.append(p)
    if fresh:
        safe(fresh)
        # Only the private mkdtemp directory of this successful build.
        check(fresh.parent==WORK and fresh.name.startswith('round%d.'%latest),fresh)
        for root, dirs, files in os.walk(fresh,followlinks=False):
            for name in dirs:
                p=Path(root)/name
                if not p.is_symlink(): safe(p)
        targets.append(fresh)
    before = shutil.disk_usage(BASE).free
    blocks = 0
    for p in targets:
        safe(p)
        if p == fresh:
            for root,dirs,files in os.walk(p):
                for name in files:
                    s=(Path(root)/name).lstat()
                    if s.st_nlink==1: blocks += s.st_blocks
        elif p.is_file():
            check(p.stat().st_nlink==1,p)
            blocks += p.stat().st_blocks
    print('删除' if apply else '预览',len(targets),'项，文件分配 %.2f MiB'%(blocks/2048))
    if not apply:
        for p in targets: print(p.relative_to(BASE))
        return
    if not STATE.exists(): save(state)
    for p in targets:
        if p == fresh: shutil.rmtree(p)
        elif p.is_dir(): p.rmdir()
        else: p.unlink()
    state['retained_images'] = sorted(p.name for n,p in images.items() if n in keep and p.exists())
    if historic:
        state['history_cleaned']=True
        save(state)
    print('卷可用空间变化 %+.2f MiB'%((shutil.disk_usage(BASE).free-before)/1048576))

def build(n,state):
    # 647 stops before the first init execve, retaining the existing md0 input.
    checkpoint = 534 if n in (647, 648, 649, 650, 652) else 596
    if n == 651:
        checkpoint = 413
    if n == 653:
        checkpoint = 535
    if n == 654:
        checkpoint = 536
    root_args = 'checkpoint=%d rd=md0' % checkpoint
    if n == 650:
        root_args += ' mz_md0_poll=1'
    if n in (651, 652, 653, 654):
        root_args += ' mz_boot_gic=1'
    if n in (653, 654):
        root_args += ' launchdsuffix=release'
    tag = str(n)+'-snapshot'
    image = OUT/('boot-meizu15-payload-'+tag+'.img')
    image_name=image.name
    old_build=state.get('builds',{}).get(str(n),{})
    old_status=old_build.get('validation_state','')
    retryable=old_status in ('build_failed','postbuild_failed','recovery_check_failed','device_checkpoint_missed')
    image_numbers=[int(k.split('-')[3]) for k in state['images'] if k != image_name]
    latest_other=max(image_numbers) if image_numbers else 0
    if image.exists():
        check(retryable and state['images'].get(image_name)==sha(image),image)
    check(n>latest_other,image)
    start_time = time.time()
    start_free = shutil.disk_usage(BASE).free
    d=Path(tempfile.mkdtemp(prefix='round%d.'%n,dir=WORK))
    print('本轮目录',d,flush=True)
    previous=state.setdefault('builds', {}).get(str(n), {})
    attempts=list(previous.get('attempts', []))
    if previous:
        previous_number=previous.get('attempt_number')
        last_number=attempts[-1].get('attempt_number') if attempts else None
        if previous_number is None or previous_number != last_number:
            prior=dict(previous)
            prior.pop('attempts', None)
            prior['attempt_number']=previous_number or 1
            attempts.append(prior)
    attempt_number=max([a.get('attempt_number', 0) for a in attempts] or [0])+1
    build_state = {
        'attempt_number': attempt_number,
        'started_at_local': time.strftime('%Y-%m-%dT%H:%M:%S%z', time.localtime(start_time)),
        'checkpoint': checkpoint,
        'boot_args': root_args,
        'validation_state': 'building',
        'free_space_before_bytes': start_free,
        'preserved_temp_dir_name': d.name,
        'edk_files_before_sha256': {},
        'attempts': attempts
    }
    label = 'MEIZU15 BUILD %d.%d' % (n, attempt_number)
    build_state['displayed_build'] = label
    build_state['payload_inputs_sha256'] = {
        name: sha(SRC/'inputs'/name) for name in ('launchd.macho','meizu15-8plus.adt')
    }
    state['builds'][str(n)] = build_state
    save(state)
    run=lambda *args,**kw: subprocess.run(args,cwd=SRC,check=True,**kw)
    esp_hash=None
    recovery = {'ok': False, 'edk_files': {}, 'edk_files_expected_sha256': {}, 'esp_sha256_expected': None}
    archived_logs={}
    xnu_files = [
        (Path('bsd/dev/arm/systemcalls.c'), XNU/'bsd/dev/arm/systemcalls.c'),
        (Path('bsd/kern/kern_exec.c'), XNU/'bsd/kern/kern_exec.c'),
        (Path('bsd/kern/bsd_init.c'), XNU/'bsd/kern/bsd_init.c'),
        (Path('osfmk/arm64/loader_return.c'), XNU/'osfmk/arm64/loader_return.c'),
        (Path('osfmk/arm64/meizu_emmc_inherited.inc'), XNU/'osfmk/arm64/meizu_emmc_inherited.inc'),
        (Path('osfmk/arm64/emmc_pio.c'), XNU/'osfmk/arm64/emmc_pio.c'),
        (Path('osfmk/arm64/emmc_pio.h'), XNU/'osfmk/arm64/emmc_pio.h'),
        (Path('osfmk/arm64/emmc_sdcc1_cmd.c'), XNU/'osfmk/arm64/emmc_sdcc1_cmd.c'),
        (Path('osfmk/arm64/emmc_sdcc1_cmd.h'), XNU/'osfmk/arm64/emmc_sdcc1_cmd.h'),
        (Path('bsd/kern/meizu_ro_probe.inc'), XNU/'bsd/kern/meizu_ro_probe.inc')
    ]
    try:
        try:
            esp_hash=sha(ESP)
            recovery['esp_sha256_expected']=esp_hash
            build_state['esp_before_sha256']=esp_hash
            for r in FILES:
                safe(EDK/r)
                shutil.copy2(EDK/r,d/r.name)
                expected=sha(d/r.name)
                check(sha(EDK/r)==expected,r)
                build_state['edk_files_before_sha256'][str(r)]=expected
                recovery['edk_files_expected_sha256'][str(r)]=expected
            build_state['xnu_build_inputs_before_sha256'] = {
                str(rel): sha(path) if path.is_file() else None for rel, path in xnu_files
            }
            save(state)
            if n in (653, 654):
                run('python3','-I','tools/user-entry-probe/verify_user_probe.py','inputs/launchd.macho')
                run('/usr/bin/codesign','--verify','--strict','inputs/launchd.macho')
            run('python3','scripts/local/install-emmc-pio.py',str(XNU))
            build_state['xnu_build_inputs_sha256'] = {
                str(rel): sha(path) for rel, path in xnu_files if path.is_file()
            }
            for r in FILES[1:]:
                data=(SRC/'edk2-msm-overlay'/r).read_text()
                if r.suffix=='.c':
                    data=data.replace('checkpoint=577 rd=md0',root_args).replace(
                        'Meizu15Launcher: looking for',label+': looking for')
                    check(root_args in data and label+':' in data,r)
                (EDK/r).write_text(data)
            data=(d/'DarwinBoot.c').read_text()
            data,count=re.subn(r'  //\n  // 578: SDCC1 .*?(?=  Print \(L"DARWINBOOT: inputs validated;)', '',data,flags=re.S)
            mark='  // Hand the kernel a way to come back.\n'
            check(count==1 and data.count(mark)==1,'DarwinBoot layout')
            data=data.replace(mark,mark+(SRC/'scripts/local/round622-uefi.inc').read_text()+'\n')
            check(not re.search(r'\(UINTN\).*0x(399A000|C0C4000|8FF00000)',data+(EDK/FILES[1]).read_text()),'unexpected MMIO')
            (EDK/FILES[0]).write_text(data)
            env=dict(os.environ,MEIZU_OUT_DIR=str(d),INITRD_FILE=str(SRC/'inputs/launchd.macho'),MEIZU_EMMC_PROBE='0',EDK_ROOT=str(EDK),
                     MEIZU_REUSE_OBJECTS='1',
                     HAKIOS_ROOT=str(XNU.parents[1]),MEIZU_PREBUILT_KERNEL='')
            (d/'start').touch()
            with (d/('build-'+tag+'-runner.log')).open('wb') as runner_log:
                run('/usr/bin/sandbox-exec','-p','(version 1)(allow default)(deny network-outbound (remote ip "*:*"))',
                    '/bin/bash','scripts/local/build-round.sh',tag,env=env,
                    stdout=runner_log,stderr=subprocess.STDOUT)
            check(KERNEL.stat().st_mtime_ns>(d/'start').stat().st_mtime_ns and
                  b' _meizu_emmc_inherited_snapshot' in run('nm',str(KERNEL),stdout=subprocess.PIPE).stdout,KERNEL)
            check(lzma.decompress((d/('kernel-'+tag+'.macho.lzma')).read_bytes())==KERNEL.read_bytes(),tag)
        finally:
            restore_errors = []
            for r in FILES:
                backup=d/r.name
                expected=recovery['edk_files_expected_sha256'].get(str(r))
                try:
                    if not expected:
                        raise RuntimeError('original hash missing')
                    if backup.is_file() and sha(backup)==expected:
                        shutil.copy2(backup,EDK/r)
                    actual = sha(EDK/r)
                    recovery['edk_files'][str(r)] = {
                        'expected_sha256': expected,
                        'actual_sha256': actual,
                        'restored': actual == expected
                    }
                    if actual != expected:
                        restore_errors.append(str(r))
                except Exception as exc:
                    recovery['edk_files'][str(r)] = {'restored': False, 'error': type(exc).__name__}
                    restore_errors.append(str(r))
            try:
                recovery['esp_sha256_actual'] = sha(ESP)
                recovery['esp_restored'] = esp_hash is not None and recovery['esp_sha256_actual'] == esp_hash
                if not recovery['esp_restored']:
                    restore_errors.append('payload/unixnu-esp.img')
            except Exception as exc:
                recovery['esp_restored'] = False
                recovery['esp_error'] = type(exc).__name__
                restore_errors.append('payload/unixnu-esp.img')
            recovery['ok'] = not restore_errors
            recovery['errors'] = restore_errors
            recovery_path = d/'recovery-check.json'
            recovery_path.write_text(json.dumps(recovery, indent=2, sort_keys=True)+'\n')
            build_state['recovery']=recovery
            if restore_errors:
                build_state['validation_state']='recovery_check_failed'
                print('恢复校验失败，保留本轮目录并检查 recovery-check.json', flush=True)
            for index,log_path in enumerate(sorted(d.rglob('*.log')),1):
                if not log_path.is_file():
                    continue
                target=OUT/('round%d-attempt-%02d-log-%02d-%s' %
                            (n,attempt_number,index,log_path.name))
                raw=sanitize_text(log_path.read_bytes().decode('utf-8','replace'))
                target.write_text(raw)
                archived_logs[str(target.relative_to(OUT))]=sha(target)
            recovery_target=OUT/('round%d-attempt-%02d-recovery-check.json' % (n,attempt_number))
            recovery_target.write_text(json.dumps(recovery,indent=2,sort_keys=True)+'\n')
            archived_logs[str(recovery_target.relative_to(OUT))]=sha(recovery_target)
            build_state['build_logs']=archived_logs
            state.setdefault('logs',{}).update(archived_logs)
            save(state)
        check(recovery['ok'], 'restore failed; inspect recovery-check.json')
        src=d/image.name
        check(src.stat().st_size>0 and src.read_bytes()[:8]==b'ANDROID!',src.name)
        digest=sha(src)
        if image.exists():
            check(sha(image)==digest,image)
        else:
            with image.open('xb') as f: f.write(src.read_bytes())
        check(sha(image)==digest,image.name)
        state['images'][image.name]=digest
        build_state.update({
            'image_sha256': digest,
            'image_size_bytes': src.stat().st_size,
            'payload_validated': True,
            'validation_state': 'awaiting_device_photo'
        })
        save(state)
        print(image,digest)
        clean(state,True,fresh=d)
        end_free = shutil.disk_usage(BASE).free
        build_state.update({
            'finished_at_local': time.strftime('%Y-%m-%dT%H:%M:%S%z'),
            'elapsed_seconds': round(time.time()-start_time, 1),
            'free_space_after_bytes': end_free,
            'free_space_delta_bytes': end_free-start_free
        })
        save(state)
        print('本轮总耗时 %.1f 秒，可用空间变化 %+.2f MiB' %
              (time.time()-start_time, (end_free-start_free)/1048576))
    except BaseException as exc:
        if build_state['validation_state'] != 'recovery_check_failed':
            build_state['validation_state'] = ('postbuild_failed' if
                build_state['validation_state']=='awaiting_device_photo' else 'build_failed')
        build_state['failure_class']=type(exc).__name__
        build_state['failure_message']=sanitize_text(str(exc))[:1000]
        failure_target=OUT/('round%d-attempt-%02d-failure.txt' % (n,attempt_number))
        failure_target.write_text(sanitize_text('%s: %s\n' % (type(exc).__name__,exc)))
        build_state['failure_artifact']={
            'path':failure_target.name,
            'sha256':sha(failure_target)
        }
        state.setdefault('logs',{})[failure_target.name]=sha(failure_target)
        save(state)
        raise
    finally:
        build_state.setdefault('finished_at_local',time.strftime('%Y-%m-%dT%H:%M:%S%z'))
        build_state.setdefault('elapsed_seconds',round(time.time()-start_time,1))
        end_free=shutil.disk_usage(BASE).free
        build_state['free_space_after_bytes']=end_free
        build_state['free_space_delta_bytes']=end_free-start_free
        snapshot=json.loads(json.dumps(build_state))
        snapshot.pop('attempts',None)
        for index,prior in enumerate(attempts):
            if prior.get('attempt_number')==attempt_number:
                attempts[index]=snapshot
                break
        else:
            attempts.append(snapshot)
        build_state['attempts']=attempts
        save(state)

if __name__=='__main__':
    parser=argparse.ArgumentParser()
    mode=parser.add_mutually_exclusive_group()
    mode.add_argument('--build',type=int)
    mode.add_argument('--passed',type=int)
    mode.add_argument('--apply',action='store_true')
    args=parser.parse_args()
    for p in (WORK,OUT):
        p.mkdir(parents=True,exist_ok=True)
    for p in (WORK,OUT): safe(p)
    with (BASE/'.round.lock').open('a') as lock:
        fcntl.flock(lock,fcntl.LOCK_EX|fcntl.LOCK_NB)
        import signal
        signal.signal(signal.SIGTERM, lambda *_: exit(143))
        check(not (EDK/'.meizu15-esp-build.lock').exists(),'EDK busy')
        state=inventory()
        if args.build: build(args.build,state)
        elif args.passed:
            name='boot-meizu15-payload-%d-snapshot.img'%args.passed
            check(sha(OUT/name)==state['images'][name],name)
            if args.passed not in state['passed']: state['passed'].append(args.passed)
            state.setdefault('builds', {}).setdefault(str(args.passed), {})['validation_state'] = 'passed_by_user_photo_checkpoint_only'
            state['builds'][str(args.passed)].update({
                'validated_at_local': time.strftime('%Y-%m-%dT%H:%M:%S%z'),
                'photo_confirmed_checkpoint': state['builds'][str(args.passed)].get('checkpoint'),
                'validation_scope': 'requested checkpoint return only; root mount and userspace remain unconfirmed'
            })
            attempts=state['builds'][str(args.passed)].get('attempts', [])
            if attempts:
                attempts[-1]['validation_state']='passed_by_user_photo_checkpoint_only'
                attempts[-1]['validated_at_local']=state['builds'][str(args.passed)]['validated_at_local']
                attempts[-1]['photo_confirmed_checkpoint']=state['builds'][str(args.passed)]['photo_confirmed_checkpoint']
                attempts[-1]['validation_scope']=state['builds'][str(args.passed)]['validation_scope']
            save(state)
        else: clean(state,args.apply,historic=True)
