from pathlib import Path
import json,hashlib,subprocess,os
paths=[Path('/tmp/km3-lift-debug-deploy-20261116/vendor/libusb-1.0.so.0'),Path('device/vendor/lys-sdk/lib/liblyscan.so'),Path('/usr/lib/gcc/x86_64-linux-gnu/12/libtsan.so'),Path('build-tsan/m37-deps/zmq-prefix/lib/libzmq.so')]
env=dict(os.environ);env['LC_ALL']='C'
for path in paths:
    real=path.resolve();header=subprocess.check_output(['readelf','-h',str(real)],text=True,env=env);dynamic=subprocess.check_output(['readelf','-d',str(real)],text=True,env=env)
    print(json.dumps({'path':str(path),'resolved':str(real),'sha256':hashlib.sha256(real.read_bytes()).hexdigest(),'header':header,'dynamic':dynamic}))
assert hashlib.sha256(paths[0].read_bytes()).hexdigest()=='392266971a4bc816ca3f7fe0b0b763306aefb242f14244b83aa8fe6b568ee57c'
assert hashlib.sha256(paths[1].read_bytes()).hexdigest()=='ac9128608479af6a50fa26c85a1f7e8cec79e8e88a53cc8318a070e06bceb071'
