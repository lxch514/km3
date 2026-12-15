import pathlib,hashlib,socket,subprocess,json,sys
try:
 assert socket.gethostname()=='iZuf6blyuuekyivahbj131Z'
 assert hashlib.sha256(pathlib.Path('/etc/km3-server/config.json').read_bytes()).hexdigest()=='e4a9ce936ea078562fcf8a4079d8ae64db941172251bc93463712cff1842fe49'
 memory=next(int(x.split()[1]) for x in pathlib.Path('/proc/meminfo').read_text().splitlines() if x.startswith('MemAvailable:'))
 assert memory>=307200
 sql="BEGIN READ ONLY;SET LOCAL statement_timeout='3s';SELECT json_build_object('server_now',clock_timestamp(),'command_count',(SELECT count(*) FROM device_commands),'pending_command_count',(SELECT count(*) FROM device_commands WHERE status IN ('queued','pending','sent','acked')),'command',(SELECT row_to_json(q) FROM (SELECT command_id,device_id,user_id,command_type,command_data,priority,status,timeout_at,created_at,sent_at,acked_at,completed_at,result,result_received_at,error_code,error_message,attempts,signed_envelope FROM device_commands WHERE command_id='01a1bb0d-9a9f-72a4-b72c-6ce15fe3bd93') q),'attempts',(SELECT coalesce(json_agg(q),'[]'::json) FROM (SELECT command_id,attempt,sent_at,ack_accepted,acked_at,error_code,error_message FROM command_attempts WHERE command_id='01a1bb0d-9a9f-72a4-b72c-6ce15fe3bd93' ORDER BY attempt) q));COMMIT;"
 r=subprocess.run(['runuser','-u','km3','--','psql','-X','-q','-v','ON_ERROR_STOP=1','-d','km3','-A','-t','-c',sql],capture_output=True,text=True,timeout=6)
 assert r.returncode==0 and len(r.stdout)<131072
 d=json.loads(r.stdout);d['memory_available_kib']=memory;print(json.dumps(d))
except BaseException:
 sys.stderr.write('fixed single public command metadata query failed\n');sys.exit(1)
