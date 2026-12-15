from pathlib import Path
import subprocess,json,hashlib,datetime,os,time
paths=['build-tsan/src/lift/test_lift_runtime','build-tsan/test_lift_p3g_p65','build-tsan/km3-lift-p3g-test-helper','build-tsan/tools/lift_bench/libkm3_lift_bench.so','build-tsan/tools/lift_bench/libkm3_ts5009_bench.so']
print(json.dumps({'utc':datetime.datetime.now(datetime.timezone.utc).isoformat(),'monotonic_us':time.monotonic_ns()//1000,'loadavg':os.getloadavg(),'cpu_count':os.cpu_count(),'binary_sha256':{p:hashlib.sha256(Path(p).read_bytes()).hexdigest() for p in paths}},indent=2))
for command in [['ps','-eo','pid,ppid,etime,pcpu,pmem,stat,comm','--sort=-pcpu'],['free','-b']]:
    result=subprocess.run(command,capture_output=True,text=True,check=True);print('COMMAND '+repr(command));print(result.stdout)
