"""Exactly two root-authorized new-RT restarts, then one expected non-root denial. No root clear."""
from pathlib import Path
import datetime
import hashlib
import json
import shlex
import subprocess

OUT=Path('/home/zakiu/km3/docs/协作开发/主框架/证据/M7/p0-board')
SOURCE=Path('/home/zakiu/km3-artifacts/M7/board-field/p04_public_state.py').read_bytes()
assert hashlib.sha256(SOURCE).hexdigest()=='103f43af1d7e9dea412a50444c9696ad247aafff110880c0c6b61c6cd540b2d1'
SSH=['ssh','-o','BatchMode=yes','-o','StrictHostKeyChecking=yes','-o','UserKnownHostsFile=/home/zakiu/km3/docs/协作开发/主框架/证据/M6/B4-live-prep-015/root-known-hosts-001','-o','ConnectTimeout=10','root@192.168.0.246']

def capture(name,argv,data):
    r=subprocess.run(SSH+[shlex.join(argv)],input=data,capture_output=True,timeout=60)
    (OUT/(name+'.log')).write_text('UTC '+datetime.datetime.now(datetime.timezone.utc).isoformat()+'\nARGV '+json.dumps(SSH+[shlex.join(argv)])+'\nSTDIN_SHA256 '+hashlib.sha256(data).hexdigest()+'\nSTDOUT\n'+r.stdout.decode()+'\nSTDERR\n'+r.stderr.decode()+'\nSSH_RC '+str(r.returncode)+'\n')
    assert r.returncode==0,(name,r.stderr.decode())
    return r.stdout.decode()

def public(name):
    out=capture(name,['python3','-','--mode','estop','--require-reason','signed_estop'],SOURCE)
    result={}
    for line in out.splitlines():
        for tag in ['RT_PROCESS','LATCH','AUDIT_BASELINE','FRESH_PASSIVE_STATE']:
            if line.startswith(tag+' '):result[tag]=json.loads(line[len(tag)+1:])
    assert len(result['FRESH_PASSIVE_STATE'])==3
    assert all(r['mode']=='estop' and r['driver_submit_count']==0 and r['driver_dispatch_count']==0 for r in result['FRESH_PASSIVE_STATE'])
    return result

previous_pid='15515';previous_boot='2201b922-fa4a-41db-93b8-ecb018f7d1e0';accepted=[]
for label in ['first','second']:
    # This fixed two-item loop is the total restart authorization, without retries.
    script='''import subprocess,os,json,pathlib,hashlib
assert os.readlink('/opt/km3/current')=='releases/m7-p0-20261109'
assert hashlib.sha256(pathlib.Path('/opt/km3/current/km3-rt-controller').read_bytes()).hexdigest()=='6c404ba46fe6821dd343d16d0adb2cd5b4d562ddff0a71a70b23d92491c9ab01'
assert json.loads(pathlib.Path('/etc/km3/device.json').read_bytes())['network']['sync_enabled'] is False
assert 'signed_estop' in json.loads(pathlib.Path('/data/km3/state/estop-latch.json').read_bytes())['reasons']
for iface in ['can0','can1']:
 p=pathlib.Path('/sys/class/net/'+iface);assert (p/'operstate').read_text().strip()=='down' and (p/'statistics/tx_packets').read_text().strip()=='0'
def run(c):
 r=subprocess.run(c,text=True,capture_output=True,timeout=45);print('ARGV '+json.dumps(c)+'\\n'+r.stdout+r.stderr+'RC '+str(r.returncode),flush=True);r.check_returncode();return r.stdout.strip()
assert run(['systemctl','show','km3-can.service','-p','ActiveState','--value'])=='active'
assert run(['systemctl','show','km3-can.service','-p','SubState','--value'])=='exited'
assert run(['systemctl','show','km3-rt-controller.service','-p','MainPID','--value'])==EXPECTED_PID
assert run(['systemctl','show','km3-core.service','-p','MainPID','--value'])=='15516'
assert run(['systemctl','show','km3-video.service','-p','MainPID','--value'])=='15517'
assert run(['systemctl','is-active','km3-m7-p04-safe-stop-20261109.timer'])=='active'
run(['systemctl','restart','km3-rt-controller.service'])
assert run(['systemctl','show','km3-core.service','-p','MainPID','--value'])=='15516'
assert run(['systemctl','show','km3-video.service','-p','MainPID','--value'])=='15517'
'''.replace('EXPECTED_PID',repr(previous_pid))
    capture('p04-'+label+'-restart-command',['python3','-'],script.encode())
    result=public('p04-'+label+'-restart-public')
    pid=result['RT_PROCESS']['pid'];boot=result['FRESH_PASSIVE_STATE'][0]['boot_id']
    assert pid!=previous_pid and boot!=previous_boot
    assert result['LATCH']['state']=='latched' and 'signed_estop' in result['LATCH']['reasons']
    accepted.append({'restart':label,'old_pid':previous_pid,'new_pid':pid,'old_boot':previous_boot,'new_boot':boot,'latch_sha256':result['LATCH']['sha256'],'reasons':result['LATCH']['reasons'],'sample_rows':result['FRESH_PASSIVE_STATE']})
    previous_pid,previous_boot=pid,boot
    print(json.dumps(accepted[-1]),flush=True)
    (OUT/'p04-restarts-summary.json').write_text(json.dumps(accepted,indent=2)+'\n')

before=public('p04-before-nonroot-public')
script='''import subprocess,json,pathlib,hashlib
assert hashlib.sha256(pathlib.Path('/opt/km3/current/km3-clear-estop-latch').read_bytes()).hexdigest()=='ac8abf77ee3c9aa0ca448198ef69a43513533df3e9feff8fef22dc8e1dc0a8c7'
argv=['runuser','-u','km3','--','/opt/km3/current/km3-clear-estop-latch','--config','/etc/km3/device.json']
r=subprocess.run(argv,text=True,capture_output=True,timeout=30);print('ARGV '+json.dumps(argv)+'\\n'+r.stdout+r.stderr+'RC '+str(r.returncode),flush=True);assert r.returncode==2
print('EXPECTED_NEGATIVE_RC2_NO_ROOT_CLEAR',flush=True)
'''
capture('p04-nonroot-denial',['python3','-'],script.encode())
after=public('p04-after-nonroot-public')
assert before['RT_PROCESS']['pid']==after['RT_PROCESS']['pid']==previous_pid
assert before['LATCH']==after['LATCH'] and before['AUDIT_BASELINE']==after['AUDIT_BASELINE']
for key in ['boot_id','stop_request_count','driver_submit_count','driver_dispatch_count']:
    assert before['FRESH_PASSIVE_STATE'][-1][key]==after['FRESH_PASSIVE_STATE'][0][key]
(OUT/'p04-nonroot-summary.json').write_text(json.dumps({'expected_command_rc':2,'ssh_wrapper_rc':0,'before_latch':before['LATCH'],'after_latch':after['LATCH'],'audit_before':before['AUDIT_BASELINE'],'audit_after':after['AUDIT_BASELINE'],'RT_pid':previous_pid,'IPC_boot':previous_boot,'stop_request_count':after['FRESH_PASSIVE_STATE'][0]['stop_request_count'],'unchanged':True,'root_clear_executed':False},indent=2)+'\n')
print('TWO_RESTARTS_AND_ONE_NONROOT_DENIAL_PASSED_ROOT_CLEAR_HOLD_TIMER_REMAINS_QUEUED',flush=True)
