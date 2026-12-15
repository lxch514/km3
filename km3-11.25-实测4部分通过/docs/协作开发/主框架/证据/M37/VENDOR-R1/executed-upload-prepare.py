import datetime,json,pathlib,subprocess
assert subprocess.run(['mountpoint','-q','/data']).returncode==0
assert subprocess.check_output(['hostname']).strip()==b'SBC3588'
assert subprocess.check_output(['uname','-m']).strip()==b'aarch64'
assert pathlib.Path('/sys/firmware/devicetree/base/serial-number').read_bytes().strip(b'\0\n')==b'f0f4bb9470d87104'
assert pathlib.Path('/proc/sys/kernel/random/boot_id').read_text().strip()=='79624970-e83a-4a21-87e2-4f21d1976ff6'
base=pathlib.Path('/data/km3/ts5009-lift');assert base.is_dir() and not base.is_symlink()
path=base/(datetime.datetime.now(datetime.timezone.utc).strftime('%Y%m%dT%H%M%S.%fZ')+'-vendor-binary');path.mkdir(exist_ok=False)
print(json.dumps({'directory':str(path),'purpose':'unaltered vendor source binary, readonly menu7/q only'}))
