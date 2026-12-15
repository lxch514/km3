#!/usr/bin/env python3
"""Reproduce delivery-only checks; does not build or connect to any device."""
import datetime
import hashlib
import json
import os
from pathlib import Path
import subprocess
import sys

root=Path(__file__).resolve().parents[7]
# Locate repository by known file without listing unrelated paths.
while not (root/'CLAUDE.md').is_file() and root != root.parent:
    root=root.parent
out=Path(__file__).resolve().parent
selection='''import sys,unittest
sys.path.insert(0,'tools/testing/lift-bench-delivery/tests')
import test_bundle_libusb as tests
suite=unittest.defaultTestLoader.loadTestsFromModule(tests)
def flatten(value):
    for item in value:
        if isinstance(item,unittest.TestSuite):yield from flatten(item)
        else:yield item
selected=unittest.TestSuite(t for t in flatten(suite) if 'test_real_elf' not in t.id())
result=unittest.TextTestRunner(verbosity=2).run(selected)
raise SystemExit(not result.wasSuccessful())
'''
steps=[('unified-fixtures',[sys.executable,'-m','unittest','discover','-s','tools/testing/lift-bench-delivery/tests','-p','test_unified_delivery.py','-v']),
       ('legacy-pure-contracts',[sys.executable,'-c',selection]),
       ('ts-delivery-fixtures',[sys.executable,'-m','unittest','discover','-s','tools/testing/ts5009-bench-delivery/tests','-p','test_delivery.py','-v']),
       ('syntax',[sys.executable,'-m','py_compile',*[str(p.relative_to(root)) for folder in ('lift-bench-delivery','ts5009-bench-delivery') for p in sorted((root/'tools/testing'/folder).glob('*.py'))]])]
receipts=[]
for label,command in steps:
    start=datetime.datetime.now(datetime.timezone.utc).isoformat()
    env=dict(os.environ, KM3_LIFT_VENDOR_LIBUSB="/tmp/km3-lift-debug-deploy-20261116/vendor/libusb-1.0.so.0")
    proc=subprocess.run(command,cwd=root,stdout=subprocess.PIPE,stderr=subprocess.PIPE,env=env)
    (out/(label+'.stdout.raw')).write_bytes(proc.stdout)
    (out/(label+'.stderr.raw')).write_bytes(proc.stderr)
    receipts.append(dict(label=label,command=command,vendor_libusb=env["KM3_LIFT_VENDOR_LIBUSB"],exit_code=proc.returncode,start_utc=start,
                         end_utc=datetime.datetime.now(datetime.timezone.utc).isoformat(),
                         stdout_sha256=hashlib.sha256(proc.stdout).hexdigest(),stderr_sha256=hashlib.sha256(proc.stderr).hexdigest()))
    print(label,proc.returncode)
(out/'pure-checks-receipt.json').write_text(json.dumps(dict(scope='pure Python logic, file fixtures and readelf existing vendor/host files; no compile/native load/SSH/hardware',steps=receipts),ensure_ascii=False,indent=2)+'\n')
raise SystemExit(any(row['exit_code'] for row in receipts))
