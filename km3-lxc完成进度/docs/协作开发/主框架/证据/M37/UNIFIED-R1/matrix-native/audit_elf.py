from pathlib import Path
import subprocess,json,hashlib,re,sys,os
root=Path('/home/zakiu/km3-worktrees/ts5009-lift');base=root/'docs/协作开发/主框架/证据/M37/UNIFIED-R1/matrix-native';label=sys.argv[1];build=root/sys.argv[2]
parent=build if label=='standalone' else build/'tools/lift_bench'
entries=[parent/'libkm3_lift_bench.so',parent/'libkm3_ts5009_bench.so',parent/'km3-lift-can-helper']
seen={p.resolve() for p in entries}
env=dict(os.environ);env['LC_ALL']='C';records=[];out=base/(label+'-elf');out.mkdir(exist_ok=True)
for entry in entries:
    path=entry.resolve();data=path.read_bytes();assert data[:4]==b'\x7fELF';record={'entry_path':str(entry.relative_to(root)),'resolved_path':str(path),'relative_to_build':str(path.relative_to(build.resolve())),'sha256':hashlib.sha256(data).hexdigest()}
    for suffix,args in [('header',['readelf','-h']),('dynamic',['readelf','-W','-d']),('dynsym',['readelf','-W','--dyn-syms']),('symbols',['nm','-D','--defined-only'])]:
        result=subprocess.run([*args,str(path)],env=env,check=True,capture_output=True,text=True);(out/(path.name+'.'+suffix)).write_text(result.stdout)
        if suffix=='header':record['machine']=re.search(r'Machine:\s*(.*)',result.stdout).group(1)
        if suffix=='dynamic':record['needed']=re.findall(r'\(NEEDED\).*?\[(.*?)\]',result.stdout);record['rpath']=re.findall(r'\((?:RPATH|RUNPATH)\).*?\[(.*?)\]',result.stdout);record['soname']=re.findall(r'\(SONAME\).*?\[(.*?)\]',result.stdout)
        if suffix=='symbols':record['exports']=[l.split()[-1] for l in result.stdout.splitlines() if l.split()]
    assert ('AArch64' in record['machine'])==(label=='arm'),record
    if 'ts5009' in path.name:
        expected={'abi_version','output_motion_abi_version','create','refresh','snapshot_json','action','validate_output_motion','move_output','close','destroy','last_error'}
        got={n.removeprefix('km3_ts5009_bench_') for n in record['exports'] if n.startswith('km3_ts5009_bench_')};assert got==expected,(path,got)
        assert not {'liblyscan.so','libusb-1.0.so.0'} & set(record['needed'])
    if label=='arm' and 'libkm3_lift_bench' in path.name:
        assert {'liblyscan.so','libusb-1.0.so.0'}<=set(record['needed']),record
        assert 'libusb_open' in record['exports']
    if label=='arm' and path.name=='km3-lift-can-helper':assert 'libkm3_lift_bench.so.2' in record['needed']
    if label=='tsan':assert 'libtsan.so.2' in record['needed'],record
    for dependency in record['needed']:
        if dependency.startswith(('libkm3','libpmp','libp65')):
            candidates={p.resolve() for p in build.rglob(dependency)}
            assert len(candidates)==1,(dependency,candidates)
            dependency_path=candidates.pop()
            if dependency_path not in seen:
                seen.add(dependency_path);entries.append(dependency_path)
    record['symlinks']=[]
    if '.so' in path.name:
        for link in sorted(path.parent.glob(path.name.split('.so')[0]+'.so*')):
            if link.is_symlink() and link.resolve()==path:
                record['symlinks'].append({'path':str(link.relative_to(build)),'target':os.readlink(link)})
    records.append(record)
(base/(label+'-elf-inventory.json')).write_text(json.dumps(records,ensure_ascii=False,indent=2)+'\n')
if label=='arm':
    cache=(build/'CMakeCache.txt').read_text()
    assert re.search(r'^KM3_LYS_SYSTEM_LIBUSB:FILEPATH=/tmp/km3-lift-debug-deploy-20261116/vendor/libusb-1.0.so.0$',cache,re.MULTILINE)
    sdk_flags=(build/'CMakeFiles/km3_lys.dir/flags.make').read_text()
    assert 'KM3_WITH_LYS_SDK=1' in sdk_flags
    sdk=root/'device/vendor/lys-sdk/lib/liblyscan.so'
    assert hashlib.sha256(sdk.read_bytes()).hexdigest()=='ac9128608479af6a50fa26c85a1f7e8cec79e8e88a53cc8318a070e06bceb071'
    (base/'arm-sdk-flags.make').write_text(sdk_flags)
    usb=Path('/tmp/km3-lift-debug-deploy-20261116/vendor/libusb-1.0.so.0');receipt={'source_sha':'PENDING','architecture':'aarch64','build_type':'Release','build_root':str(build),'artifacts':{r['relative_to_build']:r['sha256'] for r in records},'libusb':{'path':str(usb),'sha256':hashlib.sha256(usb.read_bytes()).hexdigest()},'sdk':{'path':str(sdk),'sha256':hashlib.sha256(sdk.read_bytes()).hexdigest(),'enabled_compile_definition':'KM3_WITH_LYS_SDK=1'},'artifact_layout':[{k:r[k] for k in ('entry_path','resolved_path','relative_to_build','sha256','soname','symlinks')} for r in records],'cmake_cache':{'path':str(build/'CMakeCache.txt'),'sha256':hashlib.sha256((build/'CMakeCache.txt').read_bytes()).hexdigest()},'cpp_input_aggregate_sha256':json.loads((base/'inputs-before.json').read_text())['aggregate_sha256']}
    (base/'arm-build-receipt-proposed.json').write_text(json.dumps(receipt,ensure_ascii=False,indent=2)+'\n')
print(json.dumps([{k:v for k,v in r.items() if k!='exports'} for r in records],ensure_ascii=False,indent=2))
