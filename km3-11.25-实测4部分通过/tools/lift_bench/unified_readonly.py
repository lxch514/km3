"""Explicit TS-only real read-only inventory, all native calls on the actor."""
import json
import sys
import signal


def readonly_once(owner, json_output=False):
    report, result = {}, 0
    handled = (signal.SIGINT, signal.SIGTERM, signal.SIGHUP)
    previous = {sig: signal.getsignal(sig) for sig in handled}
    class SignalExit(BaseException):
        def __init__(self, number): self.number = number
    def interrupted(number, frame):
        raise SignalExit(number)
    for sig in handled:
        signal.signal(sig, interrupted)
    owner.start()
    try:
        owner.ready.result()
        report, error, _ = owner.published()
        if error:
            result = 1
            print('只读盘点失败：'+error, file=sys.stderr)
    except SignalExit as error:
        result = 128 + error.number
        print('收到信号%d，执行只读退出策略' % error.number, file=sys.stderr)
    except KeyboardInterrupt:
        result = 130
    except Exception as error:
        result = 1
        report, _, _ = owner.published()
        print('只读盘点失败：'+str(error), file=sys.stderr)
    finally:
        for sig in handled:
            signal.signal(sig, signal.SIG_IGN)
        try:
            code, final = owner.close().result()
            if 'discovery' in final:
                report['discovery'] = final['discovery']
            report['exit'] = final.get('exit')
            if code:
                result = 1
                print('只读退出未全部确认：%s' % final.get('exit'), file=sys.stderr)
        except Exception as error:
            result = 1
            print('只读退出失败：'+str(error), file=sys.stderr)
        finally:
            for sig, handler in previous.items():
                signal.signal(sig, handler)
    if json_output:
        print(json.dumps(report, ensure_ascii=False, indent=2, allow_nan=False))
    else:
        print('TS5009 只读盘点：'+json.dumps(report, ensure_ascii=False, allow_nan=False))
    return result
