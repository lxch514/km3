#!/usr/bin/env python3
import hashlib,subprocess,sys
from pathlib import Path
real='/usr/bin/cmake'
build='/home/zakiu/km3-artifacts/M7/server-release-p1'
args=sys.argv[1:]
if not ((args[:2]==['--build',build]) or ('-S' in args and args[args.index('-S')+1]=='/home/zakiu/km3/server' and '-B' in args and args[args.index('-B')+1]==build)):
 raise SystemExit('unexpected CMake scope; refuse')
r=subprocess.run([real,*args])
if r.returncode:raise SystemExit(r.returncode)
sha=hashlib.sha256((Path(build)/'km3-server').read_bytes()).hexdigest()
print('LOCAL_FROZEN_BINARY_GUARD SHA256 '+sha,flush=True)
if sha!='694fd69b688ceaf1a84535cbe3541f7dd9a640a3e78265fe3ed340c78a7dba45':raise SystemExit('frozen binary drift; refuse before deploy CLI uploads')
