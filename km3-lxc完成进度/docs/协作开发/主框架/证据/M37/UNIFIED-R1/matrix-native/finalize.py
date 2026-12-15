from pathlib import Path
import json,re,shutil,hashlib
root=Path('/home/zakiu/km3-worktrees/ts5009-lift');base=root/'docs/协作开发/主框架/证据/M37/UNIFIED-R1/matrix-native'
after=json.loads((base/'inputs-after.json').read_text());assert after['unchanged']
summary={'source_sha':json.loads((base/'frozen-source-match.json').read_text())['frozen_source_sha'],'cpp_input_count':after['file_count'],'cpp_input_aggregate_sha256':after['aggregate_sha256'],'inputs_unchanged':True,'tests':{},'commands':{},'first_tsan_failure_retained':True,'tsan_root_cause':'unconfirmed','delivery_elf_inventories':{}}
for stage in ('03-host-ctest','06-standalone-ctest','10-tsan-ctest','10d-tsan-isolated-repro','10f-tsan-full-quiet'):
    text=(base/(stage+'.stdout')).read_text();record=json.loads((base/(stage+'.json')).read_text());match=re.search(r'(\d+)% tests passed, (\d+) tests failed out of (\d+)',text);assert match
    total=int(match[3]);passed=len(re.findall(r'\bPassed\b',text));assert passed+int(match[2])==total;assert not re.search(r'\*\*\*Skipped|Not Run',text)
    elapsed=re.search(r'Total Test time \(real\) =\s*([0-9.]+) sec',text)
    summary['tests'][stage]={'rc':record['rc'],'total':total,'passed':passed,'failed':int(match[2]),'skipped':0,'elapsed_seconds':float(elapsed[1])}
for path in sorted(base.glob('*.json')):
    value=json.loads(path.read_text())
    if isinstance(value,dict) and 'command' in value and 'rc' in value:
        summary['commands'][path.name]={'rc':value['rc'],'command':value['command']}
        if path.name!='10-tsan-ctest.json':assert value['rc']==0,(path,value)
for gate in ('03-host-ctest','06-standalone-ctest','10d-tsan-isolated-repro','10f-tsan-full-quiet'):
    assert summary['tests'][gate]['failed']==0
start=json.JSONDecoder().raw_decode((base/'10e-quiet-start.stdout').read_text())[0]
end=json.JSONDecoder().raw_decode((base/'10g-quiet-end.stdout').read_text())[0]
assert start['binary_sha256']==end['binary_sha256']
summary['quiet_start_end']={'binary_sha256_unchanged':True,'start_loadavg':start['loadavg'],'end_loadavg':end['loadavg'],'start_utc':start['utc'],'end_utc':end['utc']}
for label,build_name in [('host','build-host'),('standalone','build-lift-bench-unified'),('tsan','build-tsan'),('arm','build-arm64')]:
    build=root/build_name;shutil.copyfile(build/'CMakeCache.txt',base/(build_name+'-cache-after.txt'))
    inventory=json.loads((base/(label+'-elf-inventory.json')).read_text())
    for record in inventory:assert hashlib.sha256(Path(record['resolved_path']).read_bytes()).hexdigest()==record['sha256']
    summary['delivery_elf_inventories'][label]=[{k:v for k,v in r.items() if k!='exports'} for r in inventory]
    if label!='standalone':
        old_paths={str(p.relative_to(root)):str(p.resolve().relative_to(root)) for p in build.rglob('libkm3_ts5009_bench.so')}
        summary.setdefault('ts_dso_path_candidates',{})[label]=old_paths
(base/'summary.json').write_text(json.dumps(summary,ensure_ascii=False,indent=2)+'\n');print(json.dumps({k:v for k,v in summary.items() if k not in ('commands','delivery_elf_inventories')},ensure_ascii=False,indent=2))
