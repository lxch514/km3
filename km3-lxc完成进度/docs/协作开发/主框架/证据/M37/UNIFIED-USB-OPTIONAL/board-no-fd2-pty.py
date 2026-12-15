import errno, os, pathlib, pty, subprocess, tempfile, json
base = pathlib.Path('/data/km3/hwtools')
root = (base/'lift-bench').resolve()
assert root == base/'lift-bench-9f2a57f94a86'
with tempfile.TemporaryDirectory(prefix='m37-usb-optional-',dir='/data/km3/lift-bench-verification') as tmp:
    opener = pathlib.Path(tmp)/'python3'
    opener.write_text("""#!/bin/sh
set -eu
case "$1:$2" in
  -m:lift_bench.usb_preflight) exec /usr/bin/python3 "$@" ;;
  -m:lift_bench)
    printf 'K3_LAUNCH_ARG=%s\\n' "$@"
    [ "$#" -eq 6 ] && [ "$3" = --models ] && [ "$4" = ts5009 ] && [ "$5" = --config ] || exit 91
    exec /usr/bin/python3 "$@" --once ;;
  *) exit 92 ;;
esac
""")
    opener.chmod(0o755)
    master, slave = pty.openpty()
    env = {'PATH': tmp+':/usr/sbin:/usr/bin:/sbin:/bin', 'PYTHONDONTWRITEBYTECODE':'1'}
    try:
        child = subprocess.Popen(['./run.sh'],cwd=base/'lift-bench',env=env,stdin=slave,stdout=slave,stderr=slave)
        os.close(slave); slave=None
        rc = child.wait(timeout=10)
        chunks=[]
        while True:
            try: data=os.read(master,65536)
            except OSError as exc:
                if exc.errno==errno.EIO: break
                raise
            if not data: break
            chunks.append(data)
        output=b''.join(chunks).decode()
    finally:
        os.close(master)
        if slave is not None: os.close(slave)
    print(output,end='')
    print(json.dumps(dict(exit_code=rc,scope='real USB sysfs; default no-arg launch; final Python forced --once to keep motors offline')))
    assert rc==0 and 'K3_LAUNCH_ARG=--models' in output and 'K3_LAUNCH_ARG=ts5009' in output, (rc,output)
