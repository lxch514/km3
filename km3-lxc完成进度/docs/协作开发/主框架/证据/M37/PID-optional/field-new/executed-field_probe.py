#!/usr/bin/env python3
"""P4/P5只读现场脚本计划；默认dry-run。无任何运动/抱闸/运行帧。"""
import argparse
import hashlib
import json
from pathlib import Path
import shlex
import subprocess
from deploy_reviewed import HOST,OPTIONS
from remote_probe import NODES,READS,RATES,inventory_reads


def plan(stage,response_ids,bitrate,include_pid=False):
    payload=Path(__file__).with_name('remote_probe.py').read_bytes()
    command=['ssh',*OPTIONS,HOST,'python3 - '+ ' '.join(map(shlex.quote,[stage,json.dumps(response_ids),str(bitrate),'1' if include_pid else '0']))]
    return dict(command=command,stage=stage,remote_script_sha256=hashlib.sha256(payload).hexdigest(),
        remote_log_root='/data/km3/ts5009-lift',nodes=list(NODES),
        read_frames=list(inventory_reads(include_pid) if stage=='inventory' else READS[:1]),
        pid_query=('已显式纳入盘点' if include_pid else '暂缓，未查询') if stage=='inventory' else '此阶段不查询',
        probe_rates=list(RATES),probe_budget='each node 3x9A, 200ms window, >=50ms spacing',
        switch_condition='no valid response AND error counters grew',nonread_control_tx=0,
        restoration='finally restore initial can1 bitrate/sample-point/UP; no can0 changes',
        unknown_owner_policy='record can1/any filters, stop for root review; never stop services/processes')


def main(argv=None,runner=subprocess.run):
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--stage',choices=('probe','inventory'),required=True)
    parser.add_argument('--response-id-map',default='{}',help='root审定JSON，例如 {"141":"141","143":"143"}')
    parser.add_argument('--bitrate',type=int,choices=RATES,default=1000000)
    parser.add_argument('--include-pid',action='store_true',help='仅盘点时显式查询PID 0x30')
    parser.add_argument('--output',type=Path,required=True)
    parser.add_argument('--execute',action='store_true')
    args=parser.parse_args(argv)
    if args.include_pid and args.stage!='inventory': parser.error('--include-pid仅用于inventory')
    mapping=json.loads(args.response_id_map)
    if args.stage=='inventory' and set(mapping)!=set(NODES): parser.error('P5必须提供root审核的两节点应答ID映射')
    review=plan(args.stage,mapping,args.bitrate,args.include_pid)
    print(json.dumps(review,ensure_ascii=False,indent=2),flush=True)
    if not args.execute:
        print('仅计划，未连接设备；请root审核remote_probe.py后执行')
        return 0
    args.output.mkdir(parents=True,exist_ok=False)
    payload=Path(__file__).with_name('remote_probe.py').read_bytes()
    print('执行：'+shlex.join(review['command']),flush=True)
    timed_out=False
    try:
        result=runner(review['command'],input=payload,stdout=subprocess.PIPE,stderr=subprocess.PIPE,timeout=180)
        stdout,stderr,code=result.stdout,result.stderr,result.returncode
    except subprocess.TimeoutExpired as error:
        timed_out=True
        stdout,stderr,code=error.stdout or b'',error.stderr or b'',124
    if isinstance(stdout,str): stdout=stdout.encode('utf-8')
    if isinstance(stderr,str): stderr=stderr.encode('utf-8')
    (args.output/'field.stdout.raw').write_bytes(stdout)
    (args.output/'field.stderr.raw').write_bytes(stderr)
    (args.output/'field.json').write_text(json.dumps(dict(plan=review,exit_code=code,timeout=timed_out,
        timeout_seconds=180 if timed_out else None,
        restoration_status='local timeout: inspect remote evidence; not proven restored' if timed_out else 'inspect remote summary'),ensure_ascii=False,indent=2)+'\n')
    print(stdout.decode('utf-8','replace'),end='')
    print(stderr.decode('utf-8','replace'),end='')
    return code

if __name__=='__main__':
    raise SystemExit(main())
