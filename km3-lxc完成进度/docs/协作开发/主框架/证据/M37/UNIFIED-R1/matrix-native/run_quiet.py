from pathlib import Path
import subprocess,sys,shutil
base=Path('/home/zakiu/km3-worktrees/ts5009-lift/docs/协作开发/主框架/证据/M37/UNIFIED-R1/matrix-native');runner=base/'run_evidence.py'
def run(name,args):return subprocess.run([sys.executable,str(runner),name,*args]).returncode
run('10e-quiet-start',[sys.executable,str(base/'quiet_snapshot.py')])
result=run('10f-tsan-full-quiet',['/usr/bin/time','-v','setarch','x86_64','-R','ctest','--test-dir','build-tsan','--output-on-failure'])
run('10g-quiet-end',[sys.executable,str(base/'quiet_snapshot.py')])
for name in ['LastTest.log','LastTestsFailed.log','CTestCostData.txt']:
    source=Path('build-tsan/Testing/Temporary')/name
    if source.exists():shutil.copyfile(source,base/('10f-tsan-full-quiet-'+name))
sys.exit(result)
