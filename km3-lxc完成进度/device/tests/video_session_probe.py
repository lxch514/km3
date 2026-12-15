"""
@file video_session_probe.py
@brief T03 端到端探测：目录、会话准入、RTSP 握手与取流、释放与错误分支。
@hardware TL3588 + 板端网口（或单模块测试图源）
@note 只读探测，不改配置。媒体按框架约定走 RTSP/RTP over TCP，本脚本用裸 socket
      走一遍 OPTIONS/DESCRIBE/SETUP/PLAY，统计交织 RTP 包与 NAL 类型，
      不依赖 ffmpeg/GStreamer，板端有 python3 就能跑。
"""

import http.client
import json
import socket
import time
from collections import Counter

HOST = '127.0.0.1'
API_PORT = 8096
DEV = 'km3-video-selftest'
PROBE_SECONDS = 3.0


def req(method, path, body=None):
    conn = http.client.HTTPConnection(HOST, API_PORT, timeout=5)
    headers = {'Content-Type': 'application/json'} if body is not None else {}
    conn.request(method, path, body=body, headers=headers)
    resp = conn.getresponse()
    data = resp.read()
    conn.close()
    return resp.status, data


def as_json(data):
    try:
        return json.loads(data)
    except Exception:
        return {'raw': data[:200].decode('utf-8', 'replace')}


class RtspLink:
    """裸 RTSP 连接：发请求、读响应头与响应体、把交织的 RTP 帧留在缓冲里。"""

    def __init__(self, uri):
        host, port = uri.split('://', 1)[1].split('/', 1)[0].split(':')
        self.socket = socket.create_connection((host, int(port)), timeout=5)
        self.buffer = b''
        self.cseq = 0

    def close(self):
        try:
            self.socket.close()
        except OSError:
            pass

    def fill(self, timeout):
        self.socket.settimeout(timeout)
        try:
            chunk = self.socket.recv(65536)
        except socket.timeout:
            return False
        if not chunk:
            return False
        self.buffer += chunk
        return True

    def request(self, method, uri, extra=(), body=''):
        self.cseq += 1
        lines = ['%s %s RTSP/1.0' % (method, uri), 'CSeq: %d' % self.cseq]
        for name, value in extra:
            lines.append('%s: %s' % (name, value))
        if body:
            lines.append('Content-Length: %d' % len(body))
        self.socket.sendall(('\r\n'.join(lines) + '\r\n\r\n' + body).encode())

        while b'\r\n\r\n' not in self.buffer:
            if not self.fill(5):
                return '', '', ''
        head, _, self.buffer = self.buffer.partition(b'\r\n\r\n')
        text = head.decode('utf-8', 'replace')
        status = text.split('\r\n')[0]

        length = 0
        for line in text.split('\r\n'):
            if line.lower().startswith('content-length:'):
                length = int((line.split(':', 1)[1] or '0').strip() or 0)
        while len(self.buffer) < length:
            if not self.fill(5):
                break
        payload = self.buffer[:length]
        self.buffer = self.buffer[length:]
        return status, text, payload.decode('utf-8', 'replace')

    def drain(self, seconds):
        """收集交织帧：返回 (RTP 包数, AU 数, NAL 类型计数)。"""
        packets = 0
        access_units = 0
        nals = Counter()
        deadline = time.time() + seconds
        while time.time() < deadline:
            while len(self.buffer) >= 4 and self.buffer[0:1] == b'$':
                length = (self.buffer[2] << 8) | self.buffer[3]
                if len(self.buffer) < 4 + length:
                    break
                frame = self.buffer[4:4 + length]
                self.buffer = self.buffer[4 + length:]
                if length < 12:
                    continue
                if frame[1] & 0x80:
                    access_units += 1
                payload = frame[12:]
                if not payload:
                    continue
                packets += 1
                kind = payload[0] & 0x1F
                if kind == 28 and len(payload) > 1:   # FU-A 分片
                    if payload[1] & 0x80:             # 分片起始
                        nals[payload[1] & 0x1F] += 1
                else:
                    nals[kind] += 1
            if not self.fill(0.5):
                continue
        return packets, access_units, nals


def sdp_lines(text):
    keep = ('m=video', 'a=rtpmap', 'a=fmtp', 'a=control:', 's=KM3')
    return [line for line in text.split('\r\n') if line.startswith(keep)]


status, body = req('GET', '/api/v1/devices/%s/cameras' % DEV)
catalog = as_json(body)
cams = catalog.get('cameras', [])
print('目录               HTTP %d 相机=%d max_total=%s valid_for_ms=%s' %
      (status, len(cams), catalog.get('max_total_sessions'), catalog.get('valid_for_ms')))
for cam in cams[:2]:
    profile = cam['profiles'][0] if cam['profiles'] else {}
    print('   %-10s %-6s state=%-9s profile=%-18s transport=%s' %
          (cam['camera_id'], cam['label'], cam['state'], profile.get('profile_id'),
           profile.get('transport')))

profile0 = cams[0]['profiles'][0]['profile_id']
profile1 = cams[1]['profiles'][0]['profile_id']

payload = json.dumps({'camera_id': 'cam0', 'profile_id': profile0})
status, body = req('POST', '/api/v1/devices/%s/video-sessions' % DEV, payload)
first = as_json(body)
sid = first.get('session_id', '')
uri = first.get('stream_uri', '')
print('申请 cam0          HTTP %d sid=%s state=%s transport=%s' %
      (status, sid[:8], first.get('state'), first.get('transport')))
print('   stream_uri=%s' % uri)
print('   expires_at=%s valid_for_ms=%s' % (first.get('expires_at'), first.get('valid_for_ms')))
print('   URI 是 RTSP      %s' % ('是' if uri.startswith('rtsp://') else '否'))

status, body = req('POST', '/api/v1/devices/%s/video-sessions' % DEV, payload)
same = as_json(body)
print('同相机再申请       HTTP %d error=%s retryable=%s' %
      (status, same.get('error_code'), same.get('retryable')))

status, body = req('POST', '/api/v1/devices/%s/video-sessions' % DEV,
                   json.dumps({'camera_id': 'cam1', 'profile_id': profile1}))
other = as_json(body)
other_sid = other.get('session_id', '')
other_uri = other.get('stream_uri', '')
print('申请 cam1          HTTP %d state=%s' % (status, other.get('state')))

link = RtspLink(uri)
state, _, _ = link.request('OPTIONS', uri)
print('RTSP OPTIONS       %s' % state)

state, text, sdp = link.request('DESCRIBE', uri, [('Accept', 'application/sdp')])
print('RTSP DESCRIBE      %s' % state)
for line in sdp_lines(sdp):
    print('   %s' % line[:120])

state, text, _ = link.request('SETUP', uri + '/trackID=0',
                              [('Transport', 'RTP/AVP/TCP;unicast;interleaved=0-1')])
print('RTSP SETUP         %s' % state)
for line in text.split('\r\n'):
    if line.lower().startswith(('transport:', 'session:')):
        print('   %s' % line)

state, text, _ = link.request('PLAY', uri, [('Session', sid)])
print('RTSP PLAY          %s' % state)
for line in text.split('\r\n'):
    if line.lower().startswith(('rtp-info', 'session:')):
        print('   %s' % line)

packets, units, nals = link.drain(PROBE_SECONDS)
print('RTP 收流 %.0f 秒     包=%d 访问单元=%d 约 %.1f fps' %
      (PROBE_SECONDS, packets, units, units / PROBE_SECONDS if PROBE_SECONDS else 0))
print('NAL 类型分布       %s  (9=AUD 7=SPS 8=PPS 5=IDR 1=非关键)' % dict(nals))
link.close()

udp = RtspLink(other_uri)
udp.request('DESCRIBE', other_uri, [('Accept', 'application/sdp')])
state, _, _ = udp.request('SETUP', other_uri + '/trackID=0',
                          [('Transport', 'RTP/AVP;unicast;client_port=5000-5001')])
print('要求 UDP 的 SETUP  %s  (预期 461，本端只提供 TCP)' % state)
udp.close()

status, body = req('DELETE', '/api/v1/devices/%s/video-sessions/%s' % (DEV, sid))
print('释放会话           HTTP %d state=%s released=%s' %
      (status, as_json(body).get('state'), as_json(body).get('released')))
status, body = req('DELETE', '/api/v1/devices/%s/video-sessions/%s' % (DEV, sid))
print('重复释放           HTTP %d released=%s' % (status, as_json(body).get('released')))

after = RtspLink(uri)
state, _, _ = after.request('DESCRIBE', uri, [('Accept', 'application/sdp')])
print('已释放会话 DESCRIBE %s  (预期 404)' % state)
after.close()

status, body = req('POST', '/api/v1/devices/%s/video-sessions' % DEV,
                   json.dumps({'camera_id': 'nope', 'profile_id': 'x'}))
print('未知相机           HTTP %d error=%s' % (status, as_json(body).get('error_code')))
status, body = req('POST', '/api/v1/devices/%s/video-sessions' % DEV,
                   json.dumps({'camera_id': 'cam0', 'profile_id': 'bad-profile'}))
print('不支持档位         HTTP %d error=%s' % (status, as_json(body).get('error_code')))
status, body = req('GET', '/api/v1/devices/other-device/cameras')
print('设备 ID 不匹配     HTTP %d error=%s' % (status, as_json(body).get('error_code')))
status, body = req('GET', '/api/v1/nothing-here')
print('未知路径           HTTP %d error=%s' % (status, as_json(body).get('error_code')))

if other_sid:
    req('DELETE', '/api/v1/devices/%s/video-sessions/%s' % (DEV, other_sid))
