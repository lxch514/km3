"""只做中文展示，不改变错误事实、控制准入或恢复动作。"""
import argparse
import errno
import re

# 与 common/include/km3/error_code.hpp 保持一致；设备对象码另行解释。
ERRORS = {
    0: "正常", 1000: "内部处理错误", 1001: "请求参数无效", 1002: "尚未认证",
    1003: "没有操作权限", 1004: "请求的对象不存在", 1005: "请求过于频繁",
    2001: "设备离线或通信不可用；运动状态未知，请检查连接与供电",
    2002: "设备或主机会话忙；检查在途事务、队列及通信隔离状态",
    2003: "设备状态或通信数据异常；检查原始日志，不据此推断具体电机报警",
    2004: "等待超时或完成未确认；结果未知，请检查电机报警及行程",
    2005: "请求被拒绝；核对使能、反馈、故障/安全锁存、主机提示、审阅及坐标范围",
    2006: "本地控制权正被占用；本次请求未取得控制权",
    3001: "固件文件不存在", 3002: "固件版本不兼容", 3003: "固件下载失败",
    3004: "固件安装失败", 3005: "固件校验失败", 3006: "固件回滚被拒绝",
    4001: "配置无效", 4002: "配置存在冲突", 5001: "邀请已过期",
    5002: "邀请已使用", 5003: "邮箱已存在", 5004: "登录凭据无效",
}


def snapshot_blockers(snapshot, review=False):
    """只陈述当前缓存，不倒推历史拒绝原因。"""
    if snapshot is None:
        return []
    reasons = []
    if snapshot.fault:
        reasons.append("当前有故障或安全锁存")
    if not snapshot.online or not snapshot.fresh:
        reasons.append("当前反馈过期或未知")
    if not snapshot.enabled:
        reasons.append("当前未使能")
    if snapshot.alarm:
        reasons.append("当前主机提示待确认；!不清电机报警")
    if snapshot.busy:
        reasons.append("当前主机事务处理中")
    if review and not snapshot.review_ready:
        reasons.append("当前审阅已失效")
    return reasons


def error_text(code, context=None, snapshot=None):
    """保留原始系统码；context 仅限定已有操作语义，不猜设备故障。"""
    if code not in ERRORS:
        return "未知错误（代码%s）；请保留原始日志" % code
    text = ERRORS[code]
    if code == 2002 and context == 'mechanical_zero':
        text = "机械设零未完成；请核验零点状态并查看i诊断/会话日志，不自动重试"
    elif code == 2002 and context == 'admission':
        text = "主机事务处理中，本次未入队；检查在途事务与隔离状态后再人工操作"
    elif code == 2002 and context == 'review':
        text = "目标检查未通过；核对静止观测和在途状态，未执行运动"
    if code == 2004:
        if context == "motion":
            text = "到位超时或完成未确认；检查电机报警及行程，!仅确认主机提示"
        elif context == "special":
            text = "特殊命令等待超时，结果未知；核对回包和新鲜反馈，不重发"
        elif context == "close":
            text = "关闭条件未确认，运动或命令结果仍未知；保留句柄和日志"
    if code == 2005:
        reasons = snapshot_blockers(snapshot, review=context == "execute")
        if reasons:
            text = "请求被拒绝；" + "；".join(reasons) + "；还须重新核对审阅、坐标及软件范围"
    return "错误码 %d：%s" % (code, text)


def explain_message(message, context=None):
    """为既有保留数值的提示补解释，原文和代码不丢失。"""
    text = str(message)
    # Already expanded messages need no second annotation after += or redraw.
    if "；解释：" in text or re.search(r'错误码\s*-?\d+：', text):
        return text
    codes = re.findall(r"错误码\s*(-?\d+)|[（(]([1-5]\d{3})[）)]", text)
    codes = list(dict.fromkeys(int(a or b) for a, b in codes))
    if not codes:
        return text
    if context is None:
        context = ('mechanical_zero' if any(word in text for word in ('机械零', '机械设零')) else
                   'admission' if any(word in text for word in ('未入队', '未受理', '未提交')) else
                   'review' if any(word in text for word in ('审阅失败', '目标检查失败', '校验失败')) else
                   "special" if any(word in text for word in ("EF", "FD", "机械零", "机械设零")) else None)
    return text + "；解释：" + "；".join(error_text(code, context) for code in codes)


ACTION_NAMES = {1:'使能', 2:'停止', 3:'失能', 4:'会话设零', 5:'故障复位',
                6:'绝对目标审阅', 7:'相对目标审阅', 8:'执行目标', 9:'比例标定',
                10:'机械设零', 11:'确认主机提示', 12:'模拟故障', 13:'模拟延迟',
                14:'采集后使能', 15:'采集后机械设零', 16:'软件范围设置', 17:'整组失能采集', 18:'加减速配置', 19:'修改设备ID',
                100:'同型号组审阅', 101:'同型号组执行'}


def action_name(action):
    return ACTION_NAMES.get(action, '未知操作（动作%s）' % action)


def exception_diagnostic(exc, operation=None):
    detail = dict(exception_type=type(exc).__name__, raw_detail=str(exc))
    if operation is not None:
        detail['operation'] = operation
    if exc.__cause__ is not None:
        detail['cause_type'] = type(exc.__cause__).__name__
        detail['cause_raw_detail'] = str(exc.__cause__)
    return detail


def exception_text(exc):
    """只展示中文类别和处理方法；原始英文另存诊断字段。"""
    raw = str(exc)
    if isinstance(exc, OSError):
        labels = {errno.ENOENT: "文件或依赖不存在", errno.EACCES: "文件或目录无访问权限",
                  errno.ENOSPC: "磁盘空间不足", errno.ENOEXEC: "文件架构或格式不兼容"}
        text = labels.get(exc.errno, "文件、路径或系统资源操作失败")
        if exc.errno is not None:
            text += "（系统代码%d）" % exc.errno
        if exc.filename:
            text += "：" + str(exc.filename)
        return text + "；检查路径、权限、空间及同套交付包"
    codes = list(dict.fromkeys(int(code) for code in re.findall(
        r'(?:错误码|(?:error\s+)?code|error|result|rc|读取[^：:\n]*失败)\s*[:=：]?\s*([1-5]\d{3})(?!\d)', raw, re.IGNORECASE)))
    if any('\u4e00' <= char <= '\u9fff' for char in raw):
        # Our binding errors are Chinese and already carry actionable context.
        # Preserve field names, paths and protocol identifiers within them.
        def translate_detail(match):
            return match.group() if match.group() in ('C ABI', 'ISO CAN FD') else '原始系统诊断见日志'
        clean = re.sub(r'(?:[A-Za-z][A-Za-z_-]*[ \t]+)+[A-Za-z][A-Za-z_-]*', translate_detail, raw)
        clean = explain_message(clean)
        if codes and not re.search(r'错误码\s*-?\d+：', clean):
            clean += '；'+'；'.join(error_text(code) for code in codes)
        return clean
    if "ABI" in raw or "undefined symbol" in raw or "shared object" in raw:
        text = "共享库接口或依赖不匹配；请更新同套完整交付包"
    elif isinstance(exc, (ValueError, TypeError, OverflowError)):
        text = "输入、配置或返回数值无效；检查字段、单位与范围"
    else:
        text = "后台处理异常；请保留原始诊断日志"
    if codes:
        text = "；".join(error_text(code) for code in codes) + "；" + text
    return text


# 已核对的 CiA301 SDO 中止表与 PMMP E06 第9章报警表；只解释实际取得的原码。
SDO_ABORTS = {84082688: '分段切换位未按要求交替',
 84148224: 'SDO通信超时',
 84148225: 'SDO命令字无效或不支持',
 84148226: '块大小无效',
 84148227: '分段序号无效',
 84148228: '数据CRC校验错误',
 84148229: '设备或传输缓冲空间不足',
 100728832: '不支持此对象访问方式',
 100728833: '不能读取只写对象',
 100728834: '不能写入只读对象',
 100794368: '对象字典中不存在该对象',
 100925505: '此对象不能映射到PDO',
 100925506: '映射对象数量或总长度超过PDO容量',
 100925507: '参数组合不兼容',
 100925511: '设备内部配置不兼容',
 101056512: '硬件错误导致对象访问失败',
 101122064: '数据类型或参数长度不匹配',
 101122066: '参数长度过长',
 101122067: '参数长度过短',
 101253137: '对象子索引不存在',
 101253168: '写入值超出允许范围',
 101253169: '写入值过大',
 101253170: '写入值过小',
 101253174: '配置的最大值小于最小值',
 134217728: '设备报告一般错误',
 134217760: '数据无法传递给应用或无法保存',
 134217761: '设备处于本地控制，不能传递或保存数据',
 134217762: '当前设备状态不允许传递或保存数据',
 134217763: '对象字典生成失败或对象字典不可用'}
PMMP_ALARMS = {8960: ('电机过流', '故障', '否'),
 8977: ('电机过载', '警告', '是'),
 8978: ('电机堵转', '暂停并锁轴', '否'),
 12816: ('电源过电压', '故障', '是'),
 12817: ('过泄压值故障*', '故障', '是'),
 12832: ('电源欠电压', '故障', '是'),
 12933: ('输出相故障', '故障', '否'),
 16912: ('温度过高报警', '故障', '是'),
 16928: ('温度过低报警', '故障', '是'),
 20608: ('驱动器故障*', '故障', '否'),
 21824: ('Flash 操作故障*', '故障', '否'),
 21825: ('Flash 初始化故障*', '故障', '否'),
 21826: ('Flash 校验错误警告*', '警告', '否'),
 21827: ('Flash 用户区无参数*', '故障', '否'),
 21828: ('掉电位置存储异常', '警告', '否'),
 21829: ('掉电保存数据未存储上', '警告', '否'),
 24576: ('硬件初始化故障*', '故障', '否'),
 25376: ('参数设置错误', '故障', '是'),
 25377: ('注册故障*', '故障', '否'),
 29441: ('编码器电池低压故障', '故障', '否'),
 29442: ('编码器电池欠压报警', '警告', '是'),
 29443: ('编码器通信故障', '故障', '否'),
 29444: ('编码器多圈计数错误', '故障', '是'),
 29445: ('Z 脉冲故障*', '故障', '否'),
 29446: ('编码器故障*', '故障', '否'),
 29447: ('编码器警告*', '警告', '是'),
 29449: ('编码器电池失效故障', '故障', '否'),
 29456: ('超速', '故障', '是'),
 29953: ('通信故障', '故障', '是'),
 29954: ('CAN 被动错误', '警告', '是'),
 29955: ('CAN 接收溢出', '警告', '是'),
 34320: ('原点回归超时', '故障', '否'),
 34321: ('位置超差', '故障', '否'),
 34323: ('软件限位错误', '暂停并锁轴', '否'),
 34324: ('限位开关错误', '暂停并锁轴', '否'),
 34325: ('曲线规划计算错误', '警告', '是'),
 34326: ('目标位置溢出', '故障', '否'),
 34327: ('曲线规划参数过小', '忽略', '是'),
 34560: ('同步故障*', '故障', '否'),
 65281: ('电机参数识别故障*', '故障', '否'),
 65282: ('不能执行的命令*', '警告', '否')}

def device_error_text(code, index="603F"):
    """仅解释实际设备读值；603F是最后错误，不据此断言当前仍故障。"""
    alarm = PMMP_ALARMS.get(code)
    label = (alarm[0]+"；手册反应："+alarm[1]) if alarm else ("无设备错误记录" if code == 0 else "设备错误含义未知，请核对该型号手册")
    return "设备%s=0x%04X：%s；当前状态须结合新鲜反馈核对" % (index, code, label)


def a_pause_lock_warning(fault):
    """Bench evidence: a fresh Warning plus the retained 0x2312 record.

    603F alone is history, and Warning alone is not a blanket motion veto. This
    combination is presented as a pause/lock record, never invented Fault/1001.
    """
    return bool(fault is not None and fault.valid and fault.fresh and
                fault.warning and fault.last_device_error == 0x2312)


def fault_summary(fault, model=0):
    if fault is None:
        return '设备报警未知'
    if fault.transport_quarantined:
        return 'USB/CAN通信不可用；设备状态未知'
    if not fault.valid:
        return '设备报警未知'
    if not fault.fresh:
        return '上次设备报警，反馈过期/未知' if fault.active_alarm or fault.device_fault or fault.motion_blocked else '设备报警反馈过期/未知'
    if model == 0 and a_pause_lock_warning(fault):
        active = '活动报警；' if fault.active_alarm or fault.device_fault else ''
        return active+'当前Warning=1；历史603F=0x2312；暂停锁轴记录'
    if fault.active_alarm or fault.device_fault:
        if model == 0:
            code = fault.last_device_error
            alarm = PMMP_ALARMS.get(code)
            return '活动报警 0x%04X %s' % (code, alarm[0] if alarm else '设备报错')
        return '设备活动错误 '+p65_fault_text(fault.fault_bits)
    if fault.warning:
        return '设备警告；未观测活动错误'
    return '无活动设备报错'


# 仓库 protocol_facts: fault_mask=0x7E；厂家 CANFD通信协议 §3.3.3。
P65_FAULT_BITS = {0x02:'过压', 0x04:'过流', 0x08:'过温', 0x10:'过速',
                  0x20:'编码器故障', 0x40:'欠压/预驱故障'}


def p65_fault_text(mask):
    names = [label for bit, label in P65_FAULT_BITS.items() if mask & bit]
    unknown = mask & ~0x7E
    if unknown:
        names.append('未收录位0x%X' % unknown)
    return '0x%X %s' % (mask, '、'.join(names) if names else '未观测故障位')


def clear_result_text(model, snapshot, fault, diagnostics=None):
    """None表示尚无足够新鲜证据；绝不清软件标志来制造成功。"""
    if (fault is None or not fault.valid or not fault.fresh or fault.transport_quarantined or
            not snapshot.online or not snapshot.fresh):
        return None
    if fault.active_alarm or fault.device_fault or fault.motion_blocked:
        return '清错已处理，但设备仍有活动报错：'+fault_summary(fault, model)+'；不自动重试'
    if model == 0:
        if snapshot.enabled:
            return '清错已处理，失能状态尚未确认；请核对设备反馈'
        return '设备活动报错已清除，保持失能；需要运动时另按e'
    if not snapshot.enabled:
        return '清错已处理，重新使能尚未确认；请核对设备反馈'
    text = '未再观测设备活动报错，已重新使能'
    if diagnostics is not None and diagnostics.special_phase == 4:
        text += '；FC确认未知，详见i诊断'
    return text


def sdo_abort_text(code, index=None, subindex=None, direction=None):
    source = "收到设备SDO中止" if direction == "RX" else "本机发送SDO中止（可能为超时清理，不证明电机拒绝）" if direction == "TX" else "SDO中止（来源方向未记录）"
    obj = "；对象%04X:%02X" % (index, subindex) if index is not None and subindex is not None else ""
    return "%s 0x%08X：%s%s" % (source, code, SDO_ABORTS.get(code, "含义未收录，请保留原始回包"), obj)


class ChineseParser(argparse.ArgumentParser):
    def __init__(self, *args, **kwargs):
        kwargs.setdefault('add_help', False)
        super().__init__(*args, **kwargs)
        self._positionals.title = '位置参数'
        self._optionals.title = '选项'
        self.add_argument('-h', '--help', action='help', help='显示帮助并退出')

    def format_usage(self):
        return super().format_usage().replace('usage: ', '用法：')

    def format_help(self):
        return super().format_help().replace('usage: ', '用法：')

    def error(self, message):
        # argparse constructs English internally. Preserve only option names;
        # the detailed original string belongs to diagnostic stderr tooling.
        names = re.findall(r'--?[A-Za-z][A-Za-z0-9_-]*|\bsession\b', message)
        if 'unrecognized arguments:' in message:
            text = '无法识别的参数'
        elif 'required' in message or 'expected' in message:
            text = '缺少必需参数或参数值'
        elif 'invalid choice' in message:
            text = '参数选项值无效'
        elif 'invalid' in message:
            text = '参数数值或格式无效'
        else:
            # Explicit application errors are already Chinese.
            text = message if any('\u4e00' <= c <= '\u9fff' for c in message) else '命令行参数不符合要求'
        self.print_usage(__import__('sys').stderr)
        self.exit(2, '错误：'+text+('：'+', '.join(dict.fromkeys(names)) if names else '')+'\n')


def mechanical_origin_result(snapshot):
    """A action10 completion proves the origin event, independently of later feedback."""
    fresh = bool(snapshot.online and snapshot.fresh)
    feedback = '当前反馈新鲜，当前' if fresh else '当前反馈过期/未知，保留上次位移，上次'
    return '机械原点已确认；当前位移%.12g mm；掉电保持待验证；%s%s' % (
        snapshot.position, feedback, '使能' if snapshot.enabled else '失能')
