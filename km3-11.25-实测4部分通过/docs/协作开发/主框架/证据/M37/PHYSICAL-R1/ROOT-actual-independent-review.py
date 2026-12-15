from pathlib import Path
import json,re,collections,hashlib
E=Path('docs/协作开发/主框架/证据/M37/PHYSICAL-R1')
p=E/'actual/remote-evidence'
load=lambda f:json.loads(f.read_text())
api=[json.loads(x) for x in (p/'api.jsonl').read_text().splitlines()]
sessions={n:[json.loads(x) for x in (p/f'session-{n}/bench.jsonl').read_text().splitlines()] for n in ['readonly','control']}
tx=[];native=[]
for mode,events in sessions.items():
 for line_no,event in enumerate(events,1):
  audit=event.get('snapshot',{}).get('tx_audit',event.get('tx_audit',{}))
  assert not audit.get('overflow',False)
  for t in audit.get('records',[]):
   assert t['hal_accepted'] and t['send_attempted'] and t['hal_error']==0
   assert t['dlc']==8 and not any(t[k] for k in ['extended','remote','fd'])
   tx.append(dict(t,session=mode,native_line=line_no))
  native.append({'session':mode,'line':line_no,'event':event['event'],'node_id':event.get('node_id',event.get('result',{}).get('node_id'))})
assert len(tx)==34 and len({(t['mono_us'],t['id'],t['hex']) for t in tx})==34
rx=[]
for i,line in enumerate((p/'candump.stdout.raw').read_text().splitlines(),1):
 m=re.fullmatch(r'\s*\((\d+\.\d+)\)\s+can1\s+RX - -\s+([0-9A-Fa-f]+)\s+\[8\]\s+([0-9A-Fa-f ]+)\s*',line)
 assert m,line
 rx.append({'line':i,'realtime':m[1],'id':int(m[2],16),'hex':m[3].strip()})
assert len(rx)==34
for t,r in zip(tx,rx):
 assert t['id']==r['id'] and t['hex'].split()[0]==r['hex'].split()[0]
 if t['hex'].startswith('81 '):assert t['hex']==r['hex']
counts=collections.Counter(t['hex'].split()[0] for t in tx)
assert counts=={'9A':6,'9C':6,'8C':8,'92':6,'90':3,'94':3,'81':2},counts
brake_writes=[t for t in tx if t['hex'].startswith('8C ') and t['hex'].split()[1]!='10']
assert len(brake_writes)==1 and brake_writes[0]['id']==321 and brake_writes[0]['hex']=='8C 01 00 00 00 00 00 00'
assert not set(counts)&{'19','91','31','32','34','95','80','9B','30','33','37','38','88','A4'}
assert [e['result']['action'] for e in sessions['control'] if e['event']=='action']==[4,1,1]
assert not any(e['event']=='closed' for e in sessions['control'])
assert sessions['readonly'][-1]['exit']['readonly_zero_control_writes'] and not sessions['readonly'][-1]['tx_audit']['records']
find=lambda label:next(x for x in api if x['label']==label)
node=lambda snap,n=1:next(x for x in snap['nodes'] if x['node_id']==n)
pre=node(find('before release Full node1')['after'])
release=find('release')['after'] if any(x['label']=='release' for x in api) else next(x['after'] for x in api if x['method']=='action' and x['args']==[1,4,0,0,1])
post=node(find('release stationary first')['after']) if any(x['label']=='release stationary first' for x in api) else node(next(x['after'] for x in api if x['label'].startswith('release stationary')))
assert release['last_action']['sent'] and release['last_action']['observation_confirmed'] and release['last_action']['error']==0
assert pre['speed_dps']==0 and pre['multi_angle_raw']==-51869 and pre['brake']=='刹住'
assert post['brake']=='释放' and post['error_state']==0 and post['last_error']==0 and not post['isolated'] and not post['motion_active']
speed=int.from_bytes(bytes.fromhex(rx[29]['hex'])[4:6],'little',signed=True)
angle=lambda r:int.from_bytes(bytes.fromhex(r['hex'])[1:8],'little',signed=True)
assert speed==post['speed_dps']==11 and angle(rx[25])==-51869 and angle(rx[31])==post['multi_angle_raw']==-51865
assert post['temperature_c']==post['status2_temperature_c']==29
assert int.from_bytes(bytes.fromhex(rx[28]['hex'])[6:8],'little')==0
assert [x['id'] for x in rx[-2:]]==[321,323]
assert not any(x['hex'].split()[0]!='81' for x in rx[32:])
summary=load(p/'summary.json');result=load(E/'actual/ROOT-launch-result.json')
assert not summary['success'] and summary['stop_only'] and summary['stop_order']==[1,3] and summary['stop_errors']==[] and result['rc']==1
assert len(api)==11 and [x['label'] for x in api[-2:]]==['FAILURE STOP node1','FAILURE STOP node3']
assert all(x['error'] is None for x in api)
actions=[e for e in sessions['control'] if e['event']=='action']
assert all(e['result']['error']==0 and e['result']['sent'] for e in actions)
assert all(not e['result']['observation_confirmed'] for e in actions[-2:])
# Timing is HAL admission/attempt, not electrical delivery or actual physical stop time.
stop_tx=[t for t in tx if t['hex'].startswith('81')]
assert [t['id'] for t in stop_tx]==[321,323]
stop_attempt_delta=stop_tx[1]['mono_us']-stop_tx[0]['mono_us']
before=load(E/'actual/preflight-evidence/summary.json');after=load(E/'post-exit-os/summary.json')
for key in ['serial','boot_id','can0','protected','services','installation']:
 assert before[key]==after[key],key
assert before['serial']=='f0f4bb9470d87104' and before['boot_id']=='79624970-e83a-4a21-87e2-4f21d1976ff6'
assert not any(after['listeners'].values())
bc,ac=before['can1'][0],after['can1'][0]
assert bc['linkinfo']==ac['linkinfo']
assert ac['linkinfo']['info_data']['state']=='ERROR-ACTIVE' and ac['linkinfo']['info_data']['berr_counter']=={'tx':0,'rx':0}
assert ac['linkinfo']['info_data']['bittiming']['bitrate']==1000000 and ac['linkinfo']['info_data']['bittiming']['sample_point']==.75
for side in ['tx','rx']:
 assert ac['stats64'][side]['packets']-bc['stats64'][side]['packets']==34
 for key in bc['stats64'][side]:
  if key not in ['bytes','packets']:assert bc['stats64'][side][key]==ac['stats64'][side][key]
script_sha=hashlib.sha256((E/'physical_acceptance.py').read_bytes()).hexdigest()
assert script_sha=='7b4cbd5aed1e7b22a56636bc9f9b489aa1c611a6e363c4ea2ab094db9c4489de'
assert hashlib.sha256((E/'actual/remote-script/physical_acceptance.py').read_bytes()).hexdigest()==script_sha
checks={
 'physical_result':'ABORTED before A4: first post-release zero-speed precondition failed; physical Jog/stop performance/brake apply acceptance incomplete',
 'execute_rc':result['rc'],'source_sha':result['source_sha'],'script_sha256':script_sha,
 'api_calls':len(api),'native_events':native,'unique_native_tx_audit_records':len(tx),'directional_physical_rx_frames':len(rx),'tx_command_counts':dict(counts),
 'brake_release':{'node_id':1,'command':brake_writes[0],'write_ack_rx':rx[26],'independent_read_rx':rx[27],'following_brake_rx':rx[30],'contract':'conditional on serial single-reply, no local TX loopback; arbitrary duplicate ACK replacement indistinguishable'},
 'first_actual_post_release':{'speed_dps':speed,'raw_position_before':angle(rx[25]),'raw_position_after':angle(rx[31]),'observed_raw_delta':4,'motor_degrees_delta':0.04,'status2_rx':rx[29],'angle_rx':rx[31],'brake_rx':rx[30],'error_state':0,'temperature_c':29,'not_a_commanded_jog_overspeed':True,'comparison_speed_argument':0,'release_action_retains_prewrite_safety_samples':True},
 'stop':{'order':[1,3],'native_send_audits':stop_tx,'rx_acknowledgements':rx[-2:],'hal_attempt_delta_us':stop_attempt_delta,'note':'HAL timestamps are per-send attempts; API failure receipts share batch bounds. Neither HAL acceptance nor ACK proves physical zero speed. No post-STOP motor reads.'},
 'commanded_jog_raw':0,'observed_physical_displacement_raw':4,'last_observed_brake':{'1':'Released','3':'Applied'},'final_physical_speed_position_brake':'unverified after STOP','J1':'release succeeded, stationary and full J1 incomplete','J2_J7_and_B1':'all skipped',
 'forbidden_parameter_run_jog_apply_frames':0,'normal_control_close_destroy_after_failure':False,'retry_power_cycle_or_can_recovery':False,
 'post_exit_os':{'rc':0,'serial_boot_can0_protected_services_installation_unchanged':True,'can1_linkinfo_unchanged':True,'state':'ERROR-ACTIVE','bitrate':1000000,'sample_point':.75,'berr':{'tx':0,'rx':0},'tx_packets':ac['stats64']['tx']['packets'],'rx_packets':ac['stats64']['rx']['packets'],'tx_rx_delta':[34,34],'six_receiver_tables_empty':True},
 'review_scope':'offline independent parse of original raw evidence only; no additional hardware/CAN action'}
(E/'ROOT-actual-independent-review.json').write_text(json.dumps(checks,ensure_ascii=False,indent=2)+'\n')
print(json.dumps({k:checks[k] for k in ['physical_result','unique_native_tx_audit_records','directional_physical_rx_frames','tx_command_counts','commanded_jog_raw','observed_physical_displacement_raw','last_observed_brake','post_exit_os']},ensure_ascii=False,indent=2))
