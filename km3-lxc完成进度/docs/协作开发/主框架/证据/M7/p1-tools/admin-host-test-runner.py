import hashlib, importlib.util, tempfile, unittest
from pathlib import Path
from types import SimpleNamespace
root = Path('/home/zakiu/km3')
path = root / 'tools/testing/admin-password-reset/tests/test_recovery.py'
spec = importlib.util.spec_from_file_location('admin_host_only', path)
module = importlib.util.module_from_spec(spec)
spec.loader.exec_module(module)
with tempfile.TemporaryDirectory(prefix='km3-p1-admin-host-only-') as temporary:
    base = Path(temporary)
    binary = base / 'km3-admin-password-reset'
    manifest = base / 'build-source-manifest.txt'
    manifest.write_text('')
    digest = hashlib.sha256(manifest.read_bytes()).hexdigest()
    binary.write_text('#!/usr/bin/python3\nimport sys\nassert sys.argv[1:]==["--build-info"]\nprint(' + repr(digest) + ')\n')
    binary.chmod(0o755)
    output = base / 'output'
    output.mkdir()
    module.ARGS = SimpleNamespace(binary=str(binary), fixture='/NOT_USED_HOST_ONLY', output=str(output))
    print('LOCAL HOST LOGIC ONLY: build-info executable is a PUBLIC fake; no native/DB/SSH/systemd acceptance.')
    result = unittest.TextTestRunner(verbosity=2).run(unittest.defaultTestLoader.loadTestsFromTestCase(module.HostTests))
    raise SystemExit(0 if result.wasSuccessful() else 1)
