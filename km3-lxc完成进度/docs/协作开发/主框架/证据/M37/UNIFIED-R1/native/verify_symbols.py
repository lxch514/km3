from pathlib import Path
import ctypes,subprocess,hashlib,json
expected={'abi_version','output_motion_abi_version','create','refresh','snapshot_json','action','validate_output_motion','move_output','close','destroy','last_error'}
for path in [Path('build-host/tools/lift_bench/ts5009_bench/libkm3_ts5009_bench.so'),Path('build-ts5009-bench/libkm3_ts5009_bench.so')]:
    path=path.resolve()
    nm=subprocess.run(['nm','-D','--defined-only',str(path)],check=True,capture_output=True,text=True)
    exports={line.split()[-1].removeprefix('km3_ts5009_bench_') for line in nm.stdout.splitlines() if line.split()[-1].startswith('km3_ts5009_bench_')}
    assert exports == expected,(path,exports)
    lib=ctypes.CDLL(str(path))
    assert lib.km3_ts5009_bench_abi_version() == 1
    assert lib.km3_ts5009_bench_output_motion_abi_version() == 1
    print(json.dumps({'path':str(path),'sha256':hashlib.sha256(path.read_bytes()).hexdigest(),'export_count':len(exports),'exports':sorted(exports),'abi':1,'extension_abi':1,'create_called':False}))
