"""Root OS-only acceptance: no CAN/USB socket, no service/network mutation."""
import hashlib,json,os,pathlib,subprocess,sys

def run(argv,check=True):
 p=subprocess.run(argv,stdout=subprocess.PIPE,stderr=subprocess.PIPE,timeout=10)
 if check: assert p.returncode==0,(argv,p.returncode,p.stderr.decode(errors='replace'))
 return p.stdout.decode(errors='replace').rstrip('\n')
def file_info(path):
 p=pathlib.Path(path)
 return dict(exists=p.exists(),symlink=p.is_symlink(),sha256=hashlib.sha256(p.read_bytes()).hexdigest() if p.is_file() else None)
expected_body,expected_ts=sys.argv[1:3]
filesystem_only=sys.argv[3:]==["filesystem-only"]
assert len(sys.argv)==3 or filesystem_only
result=dict(scope='OS only; zero CAN/USB access',hostname=run(['hostname']),architecture=run(['uname','-m']),serial=pathlib.Path('/sys/firmware/devicetree/base/serial-number').read_bytes().rstrip(b'\x00\n').decode(),boot_id=pathlib.Path('/proc/sys/kernel/random/boot_id').read_text().strip())
result['services']=run(['systemctl','is-active','km3-core','km3-rt-controller','km3-video'],False)
result['can0']=json.loads(run(['ip','-j','-details','-statistics','link','show','can0']))
result['can1']=json.loads(run(['ip','-j','-details','-statistics','link','show','can1']))
result['listeners']={suffix:pathlib.Path('/proc/net/can/rcvlist_'+suffix).read_text() for suffix in ('all','fil','inv','sff','eff','err')}
result['protected']={path:file_info(path) for path in ('/etc/km3/device.json','/etc/km3/can.env')}
result['installations']={}
for name,expected in [('lift-bench',expected_body),('ts5009-bench',expected_ts)]:
 stable=pathlib.Path('/data/km3/hwtools')/name
 info=dict(stable_is_symlink=stable.is_symlink(),target=os.readlink(stable) if stable.is_symlink() else None)
 if stable.is_dir():
  info['files']={name:file_info(stable/name) for name in ('MANIFEST.json','config.json','libkm3_lift_bench.so','libkm3_ts5009_bench.so','INSTALL-RECEIPT.json')}
 result['installations'][name]=info
result['tool_processes']=[]
for proc in pathlib.Path('/proc').iterdir():
 if not proc.name.isdigit() or int(proc.name)==os.getpid(): continue
 try:
  args=(proc/'cmdline').read_bytes().split(b'\0')
  module=any(arg in (b'lift_bench',b'ts5009_bench') for arg in args)
  helper=bool(args and args[0].endswith(b'/km3-lift-can-helper'))
  maps=(proc/'maps').read_text()
  bench_maps=[line.split()[-1] for line in maps.splitlines() if '/data/km3/hwtools/' in line and ('/lift-bench' in line or '/ts5009-bench' in line)]
  if module or helper or bench_maps: result['tool_processes'].append(dict(pid=int(proc.name),comm=(proc/'comm').read_text().strip(),module=module,helper=helper,mapped_files=sorted(set(bench_maps))))
 except (FileNotFoundError,ProcessLookupError): pass
result['filesystem_only']=filesystem_only
result['motion_admitted']=False
result['state']=file_info('/data/km3/hwtools/lift-bench-state.json')
print(json.dumps(result,ensure_ascii=False,indent=2),flush=True)
assert (result['hostname'],result['architecture'],result['serial'])==('SBC3588','aarch64','f0f4bb9470d87104')
assert result['boot_id']=='44c7e872-7254-494c-af3e-4f8b8bdc6eb1'
assert result['protected']['/etc/km3/device.json']['sha256']=='44aaeaa2d7c7f3728cb2d93d18ce4f888dcaace73a0ebebfc89da4360f1f50c6'
assert not result['protected']['/etc/km3/can.env']['exists']
assert result['services']=='failed\nactive\nactive'
for name,expected in [('lift-bench',expected_body),('ts5009-bench',expected_ts)]:
 assert result['installations'][name]['stable_is_symlink'] and result['installations'][name]['target']==expected
assert not result['tool_processes'], 'existing motor test process; preserve it'
assert result['state']['sha256']=='c0f1be923eb41c69c11d2f3fadef8a77ee230e144c3ce7c01c542da46f9ae2d7'
for text in result['listeners'].values():
 assert not any(line.split() and line.split()[0] in ('can1','any') for line in text.splitlines())
can1=result['can1'][0]
assert 'UP' in can1['flags'] and can1['linkinfo']['info_data']['state']=='ERROR-ACTIVE'
assert can1['linkinfo']['info_data']['bittiming']['bitrate']==1000000
if not filesystem_only:
 assert can1['linkinfo']['info_data']['berr_counter']==dict(tx=0,rx=0)
assert result['can0'][0]['linkinfo']['info_data']['bittiming']['bitrate']==500000
