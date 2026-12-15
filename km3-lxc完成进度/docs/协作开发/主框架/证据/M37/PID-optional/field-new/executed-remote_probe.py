"""只读探测+有限临时位速率探测；仅field_probe审核执行。无运动命令。"""
import contextlib
import datetime
import hashlib
import json
from pathlib import Path
import re
import shlex
import signal
import subprocess
import sys
import time

RATES=(1000000,500000,250000,125000,100000)
NODES=("141","143")
READS=("9A00000000000000","9C00000000000000","9000000000000000",
       "9200000000000000","9400000000000000","8C10000000000000",
       "3000000000000000","3300000000000000","3700000000000000")
PID_READ="3000000000000000"


def inventory_reads(include_pid=False):
    return tuple(payload for payload in READS if include_pid or payload!=PID_READ)


def parsed_frames(text):
    frames=[]
    pattern=r"\bcan1\s+([0-9A-Fa-f]{3})\s+\[8\]\s+((?:[0-9A-Fa-f]{2}\s*){8})"
    for match in re.finditer(pattern,text):
        frames.append(dict(id=match.group(1).upper(),hex="".join(match.group(2).split()).upper()))
    return frames


def directional_frames(text):
    # can-utils candump -x long format: RX/TX and BRS/ESI precede the
    # classic [8] frame; FD length is printed as [08], RTR as remote request.
    # https://github.com/linux-can/can-utils/blob/master/candump.c
    # https://github.com/linux-can/can-utils/blob/master/lib.c
    # TX means MSG_DONTROUTE (created on local host), RX means it is absent:
    # https://docs.kernel.org/networking/can.html#returned-message-flags
    pattern=(r"\s*\(\s*\d+\.\d+\)\s+can1\s+(RX|TX)\s+-\s+-\s+"
             r"([0-9A-Fa-f]{3})\s+\[8\]\s+"
             r"([0-9A-Fa-f]{2}(?:\s+[0-9A-Fa-f]{2}){7})\s*")
    frames=[]
    for line in text.splitlines():
        match=re.fullmatch(pattern,line)
        if match:
            frames.append(dict(origin=match.group(1),id=match.group(2).upper(),
                               hex="".join(match.group(3).split()).upper()))
    return frames


def rx_packets(link):
    row=link[0]
    return row.get("stats64",row.get("stats",{})).get("rx",{}).get("packets",0)


def error_counts(value,prefix=""):
    result={}
    if isinstance(value,dict):
        for key,item in value.items():
            path=prefix+"/"+key
            if isinstance(item,int) and (key in ("bus_error","bus_off","error_warning","error_passive","errors") or
                                         ("berr_counter" in prefix and key in ("rx","tx"))):
                result[path]=item
            result.update(error_counts(item,path))
    elif isinstance(value,list):
        for index,item in enumerate(value): result.update(error_counts(item,prefix+"/"+str(index)))
    return result


def errors_increased(before,after):
    old,new=error_counts(before),error_counts(after)
    return any(new.get(key,0)>value for key,value in old.items()) or any(value>0 and key not in old for key,value in new.items())


def timing(link):
    data=link[0].get("linkinfo",{}).get("info_data",{})
    bit=data.get("bittiming",{})
    return bit.get("bitrate"),bit.get("sample_point")


def configuration(link):
    # iproute2 JSON keys are retained literally. Missing optional keys remain
    # unknown; their absence is never interpreted as zero/default/off.
    row=link[0]
    data=row.get("linkinfo",{}).get("info_data",{})
    bitrate,sample_point=timing(link)
    return dict(bitrate=bitrate,sample_point=sample_point,up="UP" in row.get("flags",[]),
                ctrlmode=data.get("ctrlmode","unknown"),restart_ms=data.get("restart_ms","unknown"),
                termination=data.get("termination","unknown"))


def on_signal(signum,_frame):
    raise InterruptedError("收到信号%d，进入finally复原"%signum)


@contextlib.contextmanager
def protect_restoration():
    previous={}
    try:
        for sig in (signal.SIGINT,signal.SIGTERM,signal.SIGHUP):
            previous[sig]=signal.signal(sig,signal.SIG_IGN)
        yield
    finally:
        for sig,handler in previous.items(): signal.signal(sig,handler)


def listeners(text):
    # These proc tables expose registered socket filters, not a complete process
    # ownership proof. Unknown can1/any entries block active probing for root review.
    result=[]
    for line in text.splitlines():
        parts=line.split()
        if parts and parts[0] in ("can1","any"):
            result.append(line)
    return result


class Evidence:
    def __init__(self):
        stamp=datetime.datetime.now(datetime.timezone.utc).strftime("%Y%m%dT%H%M%S.%fZ")
        self.root=Path("/data/km3/ts5009-lift")/(stamp+"-field")
        self.root.mkdir(parents=True,exist_ok=False)
        print("日志目录："+str(self.root),flush=True)
        self.sequence=0
        self.rows=[]

    def command(self,arguments,check=True):
        self.sequence+=1
        label="%04d"%self.sequence
        print("执行："+shlex.join(arguments),flush=True)
        result=subprocess.run(arguments,stdout=subprocess.PIPE,stderr=subprocess.PIPE,timeout=15)
        (self.root/(label+".stdout.raw")).write_bytes(result.stdout)
        (self.root/(label+".stderr.raw")).write_bytes(result.stderr)
        record=dict(command=arguments,exit_code=result.returncode,stdout=label+".stdout.raw",stderr=label+".stderr.raw")
        self.rows.append(record)
        (self.root/(label+".json")).write_text(json.dumps(record,ensure_ascii=False,indent=2)+"\n")
        print(result.stdout.decode("utf-8","replace"),end="",flush=True)
        print(result.stderr.decode("utf-8","replace"),end="",file=sys.stderr,flush=True)
        if check and result.returncode: raise RuntimeError("命令失败，退出码%d"%result.returncode)
        return result

    def link(self,name="can1"):
        result=self.command(["ip","-j","-details","-statistics","link","show",name])
        return json.loads(result.stdout)

    def save(self,name,value):
        (self.root/name).write_text(json.dumps(value,ensure_ascii=False,indent=2)+"\n")


def readonly_request(node,payload):
    if node not in NODES or payload not in READS:
        raise ValueError("只读发送白名单拒绝")
    return ["cansend","can1",node+"#"+payload]


def change_rate(evidence,rate,sample_point=None):
    if rate not in RATES: raise ValueError("不允许的探测速率")
    evidence.command(["ip","link","set","dev","can1","down"])
    command=["ip","link","set","dev","can1","type","can","bitrate",str(rate)]
    if sample_point is not None: command.extend(["sample-point",str(sample_point)])
    evidence.command(command)
    evidence.command(["ip","link","set","dev","can1","up"])


def capture(evidence,tag,directional=False):
    path=evidence.root/(tag+".candump.raw")
    error=evidence.root/(tag+".candump.stderr.raw")
    command=["candump","-t","d"]+(["-x"] if directional else [])+["can1"]
    print("执行："+shlex.join(command)+" > "+str(path),flush=True)
    output=path.open("wb"); stderr=error.open("wb")
    try:
        process=subprocess.Popen(command,stdout=output,stderr=stderr)
    except BaseException:
        output.close(); stderr.close()
        raise
    return process,output,stderr,path


def stop_capture(captured):
    process,output,stderr,path=captured
    # Only the exact child created here is terminated. Never pkill/killall.
    try:
        if process.poll() is None: process.terminate()
        try: process.wait(timeout=2)
        except subprocess.TimeoutExpired:
            process.kill(); process.wait(timeout=2)
    finally:
        output.close(); stderr.close()
    return path.read_text(errors="replace")


def probe(evidence,initial):
    if timing(initial)[0]!=1000000 or "UP" not in initial[0].get("flags",[]):
        raise RuntimeError("开工can1不是UP/1M，保留证据交root，未改速率")
    original_rate,original_sample=timing(initial)
    if original_sample is None:
        raise RuntimeError("缺少初始sample-point，无法保证精确复原，跳过探测")
    changed=False
    found=None
    try:
        for index,rate in enumerate(RATES):
            if index:
                changed=True
                change_rate(evidence,rate)
            before=evidence.link()
            captured=capture(evidence,"probe-%d"%rate)
            send_attempts=[]
            try:
                time.sleep(.05)
                for node in NODES:
                    for attempt in range(3):
                        sent=evidence.command(readonly_request(node,READS[0]),check=False)
                        send_attempts.append(dict(node=node,attempt=attempt+1,exit_code=sent.returncode))
                        # 200ms receive window also guarantees >=50ms send spacing.
                        time.sleep(.2)
            finally:
                text=stop_capture(captured)
            print(text,end="",flush=True)
            after=evidence.link()
            responses=[frame for frame in parsed_frames(text)
                       if frame["id"] in ("141","143","241","243") and frame["hex"].startswith("9A") and frame["hex"]!=READS[0]]
            rx_growth=rx_packets(after)>rx_packets(before)
            result=dict(bitrate=rate,responses=responses,rx_growth=rx_growth,send_attempts=send_attempts,
                        error_counts_grew=errors_increased(before,after),before=before,after=after)
            evidence.save("probe-%d.json"%rate,result)
            if responses and rx_growth:
                found=result
                break
            if not result["error_counts_grew"]:
                result["decision"]="无有效响应且错误计数未增长，不满足换速授权条件，跳过后续档位"
                evidence.save("probe-%d.json"%rate,result)
                break
        return found
    finally:
        # Repeated catchable signals cannot interrupt restoration. SIGKILL,
        # power loss and a severed kernel remain outside Python's guarantees.
        with protect_restoration():
            restore_errors=[]
            try:
                if changed: change_rate(evidence,original_rate,original_sample)
            except BaseException as error:
                restore_errors.append("复原命令失败："+repr(error))
            try:
                final=evidence.link()
                evidence.save("can1-restored.json",final)
                before_config,after_config=configuration(initial),configuration(final)
                evidence.save("can1-config-comparison.json",dict(before=before_config,after=after_config,
                    unknown_fields=[key for key,value in before_config.items() if value=="unknown"],
                    cumulative_counters_excluded=True))
                if before_config!=after_config:
                    restore_errors.append("初始bitrate/sample-point/UP/ctrlmode/restart_ms/termination配置不一致")
            except BaseException as error:
                restore_errors.append("复原核对失败："+repr(error))
            if restore_errors:
                evidence.save("restoration-failures.json",restore_errors)
                raise RuntimeError("；".join(restore_errors))


def inventory(evidence,response_ids,expected_bitrate,include_pid=False):
    current=evidence.link()
    if timing(current)[0]!=expected_bitrate:
        raise RuntimeError("只读盘点不改位速率；当前速率与root指定现场值不同")
    if set(response_ids)!=set(NODES): raise ValueError("必须提供两节点经审核应答ID映射")
    if any(not isinstance(value,str) or not re.fullmatch("[0-9A-F]{3}",value) or int(value,16)>0x7FF for value in response_ids.values()):
        raise ValueError("应答ID映射无效")
    results=[]
    captured=capture(evidence,"inventory",directional=True)
    try:
        time.sleep(.05)
        for node in NODES:
            for payload in inventory_reads(include_pid):
                if captured[0].poll() is not None:
                    raise RuntimeError("candump已退出，停止只读盘点，未发送下一请求")
                # Record file offset before each single request; no retries.
                offset=captured[3].stat().st_size
                before=evidence.link()
                if captured[0].poll() is not None:
                    raise RuntimeError("candump已退出，停止只读盘点，未发送下一请求")
                evidence.command(readonly_request(node,payload))
                time.sleep(.2)
                raw=captured[3].read_bytes()[offset:].decode("utf-8","replace")
                after=evidence.link()
                responses=[frame for frame in directional_frames(raw) if frame["origin"]=="RX" and
                           frame["id"]==response_ids[node] and frame["hex"].startswith(payload[:2])]
                row=dict(node=node,request=payload,response_id=response_ids[node],raw=raw,
                         responses=responses,rx_growth=rx_packets(after)>rx_packets(before))
                results.append(row)
                print(json.dumps(row,ensure_ascii=False),flush=True)
                evidence.save("inventory-requests.json",results)
                if not responses or not row["rx_growth"]:
                    raise TimeoutError("只读盘点一次未确认应答，停止全部后续硬件动作")
    finally:
        print(stop_capture(captured),end="",flush=True)
    return results


def protected_hashes(evidence):
    return evidence.command(["sha256sum","/etc/km3/device.json","/etc/km3/can.env"],check=False).stdout.decode("utf-8","replace")


def main(stage,response_ids,expected_bitrate,include_pid=False):
    for sig in (signal.SIGINT,signal.SIGTERM,signal.SIGHUP): signal.signal(sig,on_signal)
    # /data must already be mounted; this check creates no remote files.
    print("执行：mountpoint -q /data",flush=True)
    if subprocess.run(["mountpoint","-q","/data"]).returncode:
        raise RuntimeError("/data未挂载，未创建日志")
    evidence=Evidence()
    summary=dict(stage=stage,log_directory=str(evidence.root),nonread_control_tx=0)
    if stage=="inventory":
        summary["pid_query"]="已显式纳入盘点" if include_pid else "暂缓，未查询"
        summary["inventory_read_frames"]=list(inventory_reads(include_pid))
    hashes_before=None; can0_before=None
    try:
        for command in (["hostname"],["uname","-m"],["cat","/proc/sys/kernel/random/boot_id"],
                        ["cat","/sys/firmware/devicetree/base/serial-number"]):
            result=evidence.command(command,check=False)
            if command==["hostname"] and result.stdout.strip()!=b"SBC3588": raise RuntimeError("板子hostname不匹配")
            if command==["uname","-m"] and result.stdout.strip()!=b"aarch64": raise RuntimeError("板子架构不匹配")
        hashes_before=protected_hashes(evidence)
        can0_before=evidence.link("can0")
        initial=evidence.link()
        evidence.save("can1-initial.json",initial)
        evidence.command(["ip","-details","-statistics","link","show","can1"])
        unknown=[]
        for suffix in ("all","fil","inv","sff","eff","err"):
            result=evidence.command(["cat","/proc/net/can/rcvlist_"+suffix],check=False)
            unknown.extend(listeners(result.stdout.decode("utf-8","replace")))
        evidence.command(["systemctl","is-active","km3-core","km3-rt-controller","km3-video"],check=False)
        if unknown:
            summary["unknown_can1_filters"]=unknown
            raise RuntimeError("发现can1/any监听条目，保留证据交root判断；未停止服务/进程")
        if stage=="probe":
            found=probe(evidence,initial)
            summary["detected"]=found
            summary["next_step"]="交root审核应答ID后决定P5" if found else "物理层/探测条件未成立，跳P9；不部署、不运动"
        elif stage=="inventory":
            summary["inventory"]=inventory(evidence,response_ids,expected_bitrate,include_pid)
        else: raise ValueError("未知阶段")
    except BaseException as error:
        summary["failure"]=str(error)
        raise
    finally:
        summary["protected_hashes_before"]=hashes_before
        summary["protected_hashes_after"]=protected_hashes(evidence)
        summary["can0_before"]=can0_before
        summary["can0_after"]=evidence.link("can0")
        summary["commands"]=evidence.rows
        evidence.save("summary.json",summary)
        print(json.dumps(summary,ensure_ascii=False,indent=2),flush=True)
        if hashes_before is not None and summary["protected_hashes_after"]!=hashes_before:
            raise RuntimeError("受保护配置SHA256发生变化；脚本未写入，交root核查")

if __name__=="__main__":
    if len(sys.argv)!=5 or sys.argv[4] not in ("0","1"):
        raise ValueError("需要stage、应答ID映射、位速率和PID选项（0或1）")
    main(sys.argv[1],json.loads(sys.argv[2]),int(sys.argv[3]),sys.argv[4]=="1")
