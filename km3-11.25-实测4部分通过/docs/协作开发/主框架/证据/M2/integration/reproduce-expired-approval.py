#!/usr/bin/env python3
"""Build a temporary bad variant, never a production bypass or source edit."""
import hashlib,json,pathlib,re,shlex,subprocess,tempfile
root=pathlib.Path.cwd();build=pathlib.Path('/tmp/km3-mainframework-m2-host')
stage=pathlib.Path(tempfile.mkdtemp(prefix='km3-expired-approval-counterexample-'))
source=root/'device/src/middleware/runtime_pipeline.cpp'
text=source.read_text()
text,count=re.subn(r'pending\.deadline <= admission_now\s*\|\|\s*decision\.authorized_until_mono_us <= admission_now', 'pending.deadline <= admission_now',text)
assert count==1
text,count=re.subn(r'pending\.command\.deadline_mono_us\s*=\s*std::min\(\s*pending\.command\.deadline_mono_us,\s*decision\.authorized_until_mono_us\);', '',text)
assert count==1
variant=stage/'runtime_pipeline_old_authorization.cpp';variant.write_text(text)
entry=next(x for x in json.loads((build/'compile_commands.json').read_text()) if pathlib.Path(x['file'])==source)
command=shlex.split(entry['command']);command[command.index('-o')+1]=str(stage/'runtime_pipeline.o');command[command.index('-c')+1]=str(variant)
def run(argv):
 print('ARGV '+json.dumps(argv),flush=True);result=subprocess.run(argv,cwd=build);print('RC '+str(result.returncode),flush=True);return result.returncode
assert run(command)==0
assert run(['ar','rcs',str(stage/'libold_rt_pipeline.a'),str(stage/'runtime_pipeline.o')])==0
command=shlex.split((build/'CMakeFiles/test_rt_pipeline.dir/link.txt').read_text())
command[command.index('-o')+1]=str(stage/'test_old_approval')
assert 'libkm3_rt_pipeline.a' in command
command[command.index('libkm3_rt_pipeline.a')]=str(stage/'libold_rt_pipeline.a')
assert run(command)==0
print(json.dumps({'stage':str(stage),'production_source_sha256':hashlib.sha256(source.read_bytes()).hexdigest(),'temporary_bad_source_sha256':hashlib.sha256(variant.read_bytes()).hexdigest()},indent=2),flush=True)
# Expected rc=1: old approval must fail the exact same zero-additional-Submit
# and zero-additional-dispatch assertions. This runner returns that real rc.
raise SystemExit(run([str(stage/'test_old_approval')]))
