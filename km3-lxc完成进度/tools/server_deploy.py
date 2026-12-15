#!/usr/bin/env python3
"""Host-side native server build/manifest and SSH runner; default read-only VPS."""
import argparse
import hashlib
import importlib.util
import json
from pathlib import Path
import re
import shlex
import subprocess
import sys
import time

REPO = Path(__file__).resolve().parent.parent
SSH = ['ssh','-o','BatchMode=yes','-o','StrictHostKeyChecking=yes','-o','ConnectTimeout=8']


def run(argv, *, data=None):
    print('ARGV ' + shlex.join(map(str,argv)),flush=True)
    result = subprocess.run(list(map(str,argv)), input=data, text=True, capture_output=True)
    print(result.stdout,end='');print(result.stderr,end='',file=sys.stderr)
    print('RC='+str(result.returncode),flush=True)
    if result.returncode: raise RuntimeError('command failed: '+str(argv[0]))
    return result.stdout


def binary_check(path):
    info = run(['file',path])
    linked = run(['ldd',path])
    if 'x86-64' not in info or any(x in linked for x in ['not found','libasan','libubsan','libtsan','libpqxx.so']):
        raise RuntimeError('release must be native x86-64 without sanitizers/shared pqxx')
    return linked


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('operation',choices=['provision','deploy'])
    parser.add_argument('--host',required=True)
    parser.add_argument('--site',type=Path,required=True,help='external public maintenance site JSON; no credentials')
    parser.add_argument('--listen',required=True,help='VPS inspected Docker bridge gateway; never 0.0.0.0')
    parser.add_argument('--port',type=int,required=True)
    parser.add_argument('--version')
    parser.add_argument('--environment',choices=['test','demo','prod'],required=True)
    parser.add_argument('--apply',action='store_true')
    parser.add_argument('--dry-run',action='store_true')
    parser.add_argument('--build-dir',type=Path)
    parser.add_argument('--pqxx-prefix',type=Path,default=Path('/tmp/km3-m3-pqxx-native/prefix'))
    parser.add_argument('--provision-bundle',type=Path,help='reviewed packages, package-plan.json and pgdg.asc')
    args = parser.parse_args()
    if not re.fullmatch(r'(?:root@)?[A-Za-z0-9][A-Za-z0-9.-]*',args.host): parser.error('invalid host')
    remote = args.host if '@' in args.host else 'root@'+args.host
    if args.operation == 'deploy' and (not args.version or not re.fullmatch(r'[A-Za-z0-9][A-Za-z0-9_.-]{0,79}',args.version)):
        parser.error('deploy requires a safe --version')
    if args.apply and args.dry_run: parser.error('--apply and --dry-run conflict')
    helper = REPO/'tools/server_deploy_remote.py'
    spec = importlib.util.spec_from_file_location('reviewed_site', helper)
    site_module = importlib.util.module_from_spec(spec); spec.loader.exec_module(site_module)
    site = site_module.configure_site(json.loads(args.site.read_text()))
    common = ['--listen',args.listen,'--port',str(args.port),'--environment',args.environment,
              '--site-json',json.dumps(site, separators=(',', ':'))]
    print(json.dumps({'mode':'APPLY' if args.apply else 'DRY RUN','target':remote,'operation':args.operation,'environment':args.environment,
        'plan':['native Release/none + reviewed static pqxx','hash-verified release and SQL upload','peer km3 role / Unix socket PostgreSQL16','logical DB backup before --migrate-only','atomic current switch; only km3-server restart','/readyz wait with release+DB rollback including first deployment','existing KM2 and dashboard HTTPS/cert/container-state comparison']}),flush=True)
    if not args.apply:
        run(SSH+[remote,shlex.join(['python3','-','preflight',*common,*(['--fresh-provision'] if args.operation=='provision' else [])])],data=helper.read_text())
        print('DRY RUN complete: no remote uploads/writes/restarts; no local build.')
        return
    stage = '/var/lib/km3-server-deploy/' + time.strftime('%Y%m%dT%H%M%SZ',time.gmtime())+'-'+args.operation
    # Each remote mutation is explicit in the command ledger. Private stage retains rollback material.
    run(SSH+[remote,shlex.join(['install','-d','-m','0700',stage])])
    uploads = [helper, REPO/'server/deploy/systemd/km3-server.service']
    if args.operation == 'deploy':
        build = args.build_dir or Path('/tmp')/('km3-server-release-'+args.version)
        run(['cmake','-S',REPO/'server','-B',build,'-DCMAKE_BUILD_TYPE=Release','-DKM3_SANITIZER=none','-DKM3_BUILD_TESTS=OFF','-DKM3_PQXX_PREFIX='+str(args.pqxx_prefix)])
        run(['cmake','--build',build,'--parallel','2'])
        binary_check(build/'km3-server')
        uploads.append(build/'km3-server')
        files = {'km3-server': build/'km3-server'}
        for sql in sorted((REPO/'server/migrations').glob('*.sql')): files['migrations/'+sql.name] = sql
        manifest = {'schema':1,'version':args.version,'environment':args.environment,'build_type':'Release','sanitizer':'none',
            'pqxx_manifest':json.loads((args.pqxx_prefix/'manifest.json').read_text()),
            'sha256':{name:hashlib.sha256(path.read_bytes()).hexdigest() for name,path in files.items()}}
        manifest_path = build/'deployment-manifest.json';manifest_path.write_text(json.dumps(manifest,indent=2)+'\n')
        run(['scp',*SSH[1:],*uploads,remote+':'+stage+'/'])
        run(['scp',*SSH[1:],manifest_path,remote+':'+stage+'/manifest.json'])
        run(['scp',*SSH[1:],'-r',REPO/'server/migrations',remote+':'+stage+'/migrations'])
    else:
        if not args.provision_bundle: parser.error('--apply provision requires --provision-bundle')
        bundle = args.provision_bundle
        for required in ['pgdg.asc','package-plan.json','SHA256SUMS','packages','rollback-packages.sh','rollback']:
            if not (bundle/required).exists(): parser.error('incomplete provision bundle: '+required)
        run(['scp',*SSH[1:],*uploads,bundle/'pgdg.asc',bundle/'package-plan.json',bundle/'SHA256SUMS',bundle/'rollback-packages.sh',remote+':'+stage+'/'])
        run(['scp',*SSH[1:],'-r',bundle/'packages',remote+':'+stage+'/packages'])
        run(['scp',*SSH[1:],'-r',bundle/'rollback',remote+':'+stage+'/rollback'])
        run(SSH+[remote,'cd '+shlex.quote(stage)+' && sha256sum --check --strict SHA256SUMS'])
    command = ['python3',stage+'/server_deploy_remote.py',args.operation,'--apply','--stage',stage,*common]
    if args.version: command.extend(['--version',args.version])
    run(SSH+[remote,shlex.join(command)])
    print('Retained private rollback stage: '+stage)

if __name__ == '__main__':
    try: main()
    except (RuntimeError,OSError,subprocess.SubprocessError) as error:
        print('DEPLOYMENT STOP: '+str(error),file=sys.stderr);raise SystemExit(1)
