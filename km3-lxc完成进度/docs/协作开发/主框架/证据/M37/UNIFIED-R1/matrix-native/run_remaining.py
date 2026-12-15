from pathlib import Path
import subprocess,sys,json,shutil
root=Path('/home/zakiu/km3-worktrees/ts5009-lift');base=root/'docs/协作开发/主框架/证据/M37/UNIFIED-R1/matrix-native';runner=base/'run_evidence.py'
assert json.loads((base/'03-host-ctest.json').read_text())['rc']==0
stages=[
('04-standalone-config',['cmake','-S','device/tools/lift_bench','-B','build-lift-bench-unified','-DCMAKE_BUILD_TYPE=Debug','-DKM3_BENCH_SANITIZER=none','-DKM3_SANITIZER=none','-DKM3_BUILD_TESTS=ON']),
('05-standalone-build',['cmake','--build','build-lift-bench-unified','-j8']),
('06-standalone-ctest',['ctest','--test-dir','build-lift-bench-unified','--output-on-failure']),
('07-standalone-elf',[sys.executable,str(base/'audit_elf.py'),'standalone','build-lift-bench-unified']),
('08-tsan-config',['env','PKG_CONFIG_PATH='+str(root/'build-tsan/m37-deps/zmq-prefix/lib/pkgconfig'),'cmake','-S','device','-B','build-tsan','-U','*ZMQ*','-U','*ZeroMQ*','-U','*zmq*','-DCMAKE_BUILD_TYPE=Debug','-DKM3_SANITIZER=thread','-DKM3_BUILD_TESTS=ON','-DKM3_BENCH_SANITIZER=none','-DCMAKE_EXE_LINKER_FLAGS=-L/usr/lib/gcc/x86_64-linux-gnu/12','-DCMAKE_SHARED_LINKER_FLAGS=-L/usr/lib/gcc/x86_64-linux-gnu/12','-DCMAKE_MODULE_LINKER_FLAGS=-L/usr/lib/gcc/x86_64-linux-gnu/12','-DCMAKE_BUILD_RPATH='+str(root/'build-tsan/m37-deps/zmq-prefix/lib')]),
('09-tsan-build',['cmake','--build','build-tsan','-j8']),
('10-tsan-ctest',['setarch','x86_64','-R','ctest','--test-dir','build-tsan','--output-on-failure']),
('11-tsan-elf',[sys.executable,str(base/'audit_elf.py'),'tsan','build-tsan']),
('12-arm-config',['cmake','-S','device','-B','build-arm64','-DCMAKE_TOOLCHAIN_FILE='+str(root/'device/cmake/aarch64-linux-gnu.cmake'),'-DCMAKE_BUILD_TYPE=Release','-DKM3_SANITIZER=none','-DKM3_BUILD_TESTS=ON','-DKM3_BENCH_SANITIZER=none','-DKM3_LYS_SYSTEM_LIBUSB=/tmp/km3-lift-debug-deploy-20261116/vendor/libusb-1.0.so.0']),
('13-arm-build',['cmake','--build','build-arm64','-j8']),
('14-arm-elf-receipt',[sys.executable,str(base/'audit_elf.py'),'arm','build-arm64']),
('15-input-hashes-after',[sys.executable,str(base/'hash_inputs.py'),'after'])]
for name,command in stages:
    print('START '+name,flush=True)
    result=subprocess.run([sys.executable,str(runner),name,*command],cwd=root)
    if result.returncode:sys.exit(result.returncode)
    if 'ctest' in command:
        test_dir=root/command[command.index('--test-dir')+1]
        for filename in ('LastTest.log','LastTestsFailed.log','CTestCostData.txt'):
            source=test_dir/'Testing/Temporary'/filename
            if source.exists():shutil.copyfile(source,base/(name+'-'+filename))
    print('DONE '+name,flush=True)
