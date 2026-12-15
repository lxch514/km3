from pathlib import Path
import re,json,collections,hashlib,subprocess
E=Path('docs/协作开发/主框架/证据/M37/PHYSICAL-R2');P=E/'actual/remote-evidence'
load=lambda p:json.loads(p.read_text())
api=[json.loads(l) for l in (P/'api.jsonl').read_text().splitlines()];summary=load(P/'summary.json')
tx=[];events={}
for mode in ['readonly','control']:
 events[mode]=[json.loads(l) for l in (P/f'session-{mode}/bench.jsonl').read_text().splitlines()]
 for n,event in enumerate(events[mode],1):
  audit=event.get('snapshot',{}).get('tx_audit',event.get('tx_audit',{}));assert not audit.get('overflow',False)
  for t in audit.get('records',[]):
   assert t['hal_accepted'] and t['send_attempted'] and t['hal_error']==0 and t['dlc']==8 and not any(t[k] for k in ['extended','fd','remote'])
   tx.append(dict(t,session=mode,event_line=n))
assert len(tx)==60 and len({(t['mono_us'],t['id'],t['hex']) for t in tx})==60
rx=[]
for number,line in enumerate((P/'candump.stdout.raw').read_text().splitlines(),1):
 m=re.fullmatch(r'\s*\((\d+\.\d+)\)\s+can1\s+RX - -\s+([0-9A-Fa-f]+)\s+\[8\]\s+([0-9A-Fa-f ]+)\s*',line);assert m,line
 rx.append({'line':number,'realtime':m[1],'id':int(m[2],16),'hex':m[3].strip()})
assert len(rx)==60
for t,r in zip(tx,rx):assert t['id']==r['id'] and t['hex'].split()[0]==r['hex'].split()[0]
counts=collections.Counter(t['hex'].split()[0] for t in tx)
assert counts=={'9A':12,'9C':12,'8C':13,'92':11,'90':4,'94':4,'A4':1,'81':3}
assert not set(counts)&{'19','91','31','32','34','95','80','9B','30','33','37','38','88'}
writes=[t for t in tx if t['hex'].startswith('8C ') and t['hex'].split()[1]!='10'];assert len(writes)==1 and writes[0]['hex']=='8C 01 00 00 00 00 00 00'
a4=next(t for t in tx if t['hex'].startswith('A4'));a4bytes=bytes.fromhex(a4['hex']);speed_limit=int.from_bytes(a4bytes[2:4],'little');target=int.from_bytes(a4bytes[4:8],'little',signed=True)
assert (speed_limit,target)==(3600,-48266) and a4['id']==321
settle=summary['release_settle'][0];assert settle['passed'] and not settle['timeout'] and [s['speed_dps'] for s in settle['samples']]==[2,0,0]
assert [s['position_raw'] for s in settle['samples']]==[-51867,-51866,-51866] and settle['zero_pair_interval_ns']==59101000
j1=next(e for e in api if e['label']=='J1 Full node1')['after']['nodes'][0];assert j1['error_state']==0 and j1['brake']=='释放' and j1['speed_dps']==0
monitor=next(e for e in api if e['label']=='J2 monitor node1');assert monitor['error']=='BenchError: 台架返回错误 2003'
node=monitor['after']['nodes'][0];assert node['abort_reason']==7 and node['abort_stop_sent'] and node['abort_stop_error']==0 and node['isolated'] and node['last_error']==2003 and node['error_state']==0
bad=next(r for r in rx if r['hex']=='9C 16 0E FF 62 0F 24 F6');actual_speed=int.from_bytes(bytes.fromhex(bad['hex'])[4:6],'little',signed=True);assert actual_speed==3938 and actual_speed*100>speed_limit*105
last5=rx[-5:];assert [r['hex'].split()[0] for r in last5]==['9A','9C','81','81','81'] and [r['id'] for r in rx[-3:]]==[321,321,323]
assert [e['label'] for e in api[-2:]]==['FAILURE STOP node1','FAILURE STOP node3']
assert not any(e['event']=='closed' for e in events['control']);assert events['readonly'][-1]['exit']['readonly_zero_control_writes'] and events['readonly'][-1]['tx_audit']['records']==[]
assert not summary['success'] and summary['stop_order']==[1,3] and summary['stop_errors']==[]
pre=load(E/'preflight/summary.json');post=load(E/'post-exit-os/summary.json');assert all(pre[k]==post[k] for k in ['serial','boot_id','can0','protected','services','installation']) and not any(post['listeners'].values())
a,b=pre['can1'][0],post['can1'][0];assert a['linkinfo']==b['linkinfo']
assert b['stats64']['tx']['packets']==b['stats64']['rx']['packets']==72
init=load(E/'initial-readonly/remote-evidence/summary.json');assert init['success'] and len(init['matches'])==12
initialtx=[]
for e in [json.loads(l) for l in (E/'initial-readonly/remote-evidence/bench.jsonl').read_text().splitlines()]:
 initialtx+=e.get('snapshot',{}).get('tx_audit',e.get('tx_audit',{})).get('records',[])
assert len(initialtx)==12
assert all(int(t['hex'].split()[0],16) in [0x9A,0x9C,0x8C,0x92,0x90,0x94] for t in initialtx)
assert node['cumulative_raw']==node['session_cumulative_raw']==3600
helper=(E/'physical_acceptance.py').read_bytes();assert hashlib.sha256(helper).hexdigest()=='5985997b882fc2796a801de27f76f0b44417db0308107c74a5d49f3d35d02f72'
assert (E/'actual/remote-script/physical_acceptance.py').read_bytes()==helper
result={'rc':0,'execution_rc':1,'hardware_outcome':'J1 and release settling passed; J2 commanded once but aborted on measured overspeed, physical acceptance incomplete','source_sha':'d0d58565ca40067a57abba1c1978c58e04cd0286','script_sha256':hashlib.sha256(helper).hexdigest(),'boot_id':pre['boot_id'],'api_calls':len(api),'unique_attempt_native_tx_records':len(tx),'attempt_directional_physical_rx':len(rx),'preceding_initial_readonly_tx_rx':12,'all_this_round_tx_rx':72,'tx_command_counts':dict(counts),'release_settle':settle,'J1_passed':True,'J2':{'node_id':1,'requested_raw':3600,'start_raw':-51866,'target_raw':target,'commanded_limit_dps':speed_limit,'wire_request':a4,'wire_A4_reply':next(r for r in rx if r['hex'].startswith('A4')),'first_monitor_9C':bad,'decoded_speed_dps':actual_speed,'hard_abort_threshold_dps':3780,'percent_over_commanded_limit':(actual_speed-speed_limit)*100/speed_limit,'driver_error':2003,'motor_error_state':0,'abort_reason':7,'driver_automatic_STOP':rx[-3],'no_fresh_92_after_motion':True},'stop':{'RX':rx[-3:],'driver_auto_then_outer_order':[1,1,3],'all_hal_accepted':True,'all_three_physical_ACKs':True,'physical_zero_speed_stop_distance_not_measured':True},'total_commanded_jog_reserved_raw':3600,'physical_final_position_speed':'unverified after A4/STOP; retained -51866 is pre-motion, not final','brake':{'last_physical_node1':'Released before motion','driver_node1_after_abort':'Unknown, safety samples invalidated','last_physical_node3':'Applied at initial Full; never released','restoration':'not performed or verified'},'J3_J7_and_B1':'all skipped','forbidden_parameter_run_apply_frames':0,'hardware_retry_or_power_cycle_by_agent':False,'post_exit_os':{'rc':0,'identity_boot_can0_protected_services_installation_unchanged':True,'can1_linkinfo_unchanged':True,'can1_tx_rx':[72,72],'state':b['linkinfo']['info_data']['state'],'berr':b['linkinfo']['info_data']['berr_counter'],'xstats':b['linkinfo']['info_xstats'],'six_tables_empty':True},'scope':'offline independent raw parse only; no CAN action after failure except required STOPs; post-exit OS only'}
(E/'ROOT-actual-independent-review.json').write_text(json.dumps(result,ensure_ascii=False,indent=2)+'\n');print(json.dumps({k:result[k] for k in ['hardware_outcome','unique_attempt_native_tx_records','attempt_directional_physical_rx','all_this_round_tx_rx','tx_command_counts','stop','post_exit_os']},ensure_ascii=False,indent=2))
