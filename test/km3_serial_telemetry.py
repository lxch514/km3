"""Telemetry and encoder commands for the FTDI climate and external encoder buses."""
from contextlib import contextmanager, suppress
import fcntl
from pathlib import Path
import os
import select
import struct
import subprocess
import tempfile
import termios
from threading import Lock, Thread
import time


def usb_port(serial, channel):
    return Path(f"/dev/serial/by-id/usb-FTDI_USB__-__Serial_Converter_{serial}-if{channel:02d}-port0")


CLIMATE_PORT = usb_port("FTBEPGKW", 2)
ENCODER_PORTS = {f"0x{0x141 + i:X}": usb_port("FTB630O7", i) for i in range(4)}
COUNTS_PER_TURN = 131072
ZERO_TOLERANCE_COUNTS = 128
COUNTER_MODULUS = 65536 * COUNTS_PER_TURN
RESET_CODES = {"recover": 0xBA, "zero_single": 0xC2, "zero_turns": 0x62}
ENCODER_ACTIONS = {axis: Lock() for axis in ENCODER_PORTS}
ZERO_WRAP_DIR = Path(os.environ.get("KM3_EI08_ZERO_DIR", "/root/test/.km3-ei08-zeros"))
MAX_AGE = 5.0
SENSOR_CONTROL_DIR = Path(os.environ.get("KM3_SENSOR_CONTROL_DIR", "/run/km3-test-sensors"))
PAUSED_STATUS = "采集已暂停"
READINGS = {}


def owners(path):
    process = subprocess.run(["fuser", str(path)], capture_output=True, text=True, timeout=2)
    if process.returncode == 1 and not process.stderr.strip():
        return set()
    if process.returncode:
        raise OSError("无法检查串口占用")
    return {int(pid) for pid in process.stdout.split()}


def sensors_paused():
    return (SENSOR_CONTROL_DIR / "paused").exists()


@contextmanager
def serial_port(path, baud):
    SENSOR_CONTROL_DIR.mkdir(mode=0o700, parents=True, exist_ok=True)
    # stop all waits on the exclusive side after publishing the pause flag.
    with (SENSOR_CONTROL_DIR / "serial.lock").open("a") as lock:
        fcntl.flock(lock.fileno(), fcntl.LOCK_SH)
        if sensors_paused():
            raise OSError(PAUSED_STATUS)
        with open_serial_port(path, baud) as fd:
            yield fd


@contextmanager
def open_serial_port(path, baud):
    if not path.exists():
        raise OSError("串口未连接")
    if owners(path):
        raise OSError("串口已占用")
    fd = os.open(path, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK | os.O_CLOEXEC)
    original = None
    try:
        fcntl.ioctl(fd, termios.TIOCEXCL)
        if owners(path) - {os.getpid()}:
            raise OSError("串口已占用")
        original = termios.tcgetattr(fd)
        config = termios.tcgetattr(fd)
        speed = getattr(termios, f"B{baud}")
        config[:6] = [0, 0, termios.CLOCAL | termios.CREAD | termios.CS8, 0, speed, speed]
        config[6][termios.VMIN] = config[6][termios.VTIME] = 0
        termios.tcsetattr(fd, termios.TCSANOW, config)
        actual = termios.tcgetattr(fd)
        if actual[4:6] != [speed, speed] or actual[2] & (termios.CSIZE | termios.PARENB | termios.CSTOPB) != termios.CS8:
            raise OSError("串口参数回读不符")
        yield fd
    finally:
        if original is not None:
            with suppress(OSError, termios.error):
                termios.tcsetattr(fd, termios.TCSANOW, original)
        with suppress(OSError):
            fcntl.ioctl(fd, termios.TIOCNXCL)
        os.close(fd)


def crc16(data):
    crc = 0xffff
    for byte in data:
        crc ^= byte
        for _ in range(8):
            crc = (crc >> 1) ^ (0xa001 if crc & 1 else 0)
    return crc


def request(fd, data, match, timeout):
    termios.tcflush(fd, termios.TCIFLUSH)
    if os.write(fd, data) != len(data):
        raise OSError("串口发送不完整")
    deadline = time.monotonic() + timeout
    buffer = b""
    while (remaining := deadline - time.monotonic()) > 0:
        if not select.select([fd], [], [], remaining)[0]:
            break
        received = os.read(fd, 512)
        if not received:
            raise OSError("串口连接中断")
        buffer += received
        record = match(buffer)
        if record is not None:
            return record
        buffer = buffer[-32:]
    return {"status": "无有效应答"}


def climate_value(data, address):
    header = bytes([address, 4, 4])
    for i in range(len(data) - 8):
        frame = data[i:i + 9]
        if frame.startswith(header) and crc16(frame) == 0:
            temp, humidity = struct.unpack(">HH", frame[3:7])
            if temp >= 10000:
                temp = 10000 - temp
            if humidity > 1000:
                return {"status": "湿度值异常"}
            return {"status": "OK", "temp_c": temp / 10, "humidity_rh": humidity / 10}
    for i in range(len(data) - 4):
        frame = data[i:i + 5]
        if frame[:2] == bytes([address, 0x84]) and crc16(frame) == 0:
            return {"status": f"Modbus 异常 0x{frame[2]:02X}"}
    return None


def climate_read(fd, address):
    body = struct.pack(">BBHH", address, 4, 0, 2)
    query = body + struct.pack("<H", crc16(body))
    time.sleep(.07)  # shared Modbus bus settling interval used by the existing detector
    return request(fd, query, lambda data: climate_value(data, address), .45)


def xor_valid(frame):
    checksum = 0
    for byte in frame:
        checksum ^= byte
    return checksum == 0


def encoder_value(data):
    for i in range(len(data) - 10):
        frame = data[i:i + 11]
        if frame[0] != 0x1a or frame[1] & 0xcf or frame[5] != 0x11 or frame[8] or frame[9] & 0x1a:
            continue
        single_turn = int.from_bytes(frame[2:5], "little")
        if not xor_valid(frame) or single_turn >= COUNTS_PER_TURN:
            continue
        alarm = frame[9]
        warnings = []
        if alarm & 0x40:
            warnings.append("电池故障")
        if alarm & 0x80:
            warnings.append("电池低压")
        raw_whole_turns = int.from_bytes(frame[6:8], "little")
        reading = {"status": "OK", "raw_whole_turns": raw_whole_turns, "single_turn": single_turn,
                   "status_flags": frame[1], "alarm_flags": alarm, "warnings": warnings}
        if alarm & 0x3f:
            reading["status"] = f"位置异常 0x{alarm:02X}"
        else:
            # Center the wrapping 16-bit counter around the encoder's own zero.
            whole_turns = int.from_bytes(frame[6:8], "little", signed=True)
            reading["turns"] = whole_turns + single_turn / COUNTS_PER_TURN
        return reading
    return None


def encoder_read(fd):
    return request(fd, b"\x1a", encoder_value, .25)


def short_encoder_reply(data, command):
    for i in range(len(data) - 5):
        frame = data[i:i + 6]
        if frame[0] == command and not frame[1] & 0xcf and xor_valid(frame):
            return frame
    return None


def short_encoder_request(fd, command, timeout=.15):
    return request(fd, bytes([command]), lambda buffer: short_encoder_reply(buffer, command), timeout)


def reset_burst(fd, action):
    command = RESET_CODES[action]
    last_reply = None
    for _ in range(10):
        time.sleep(.001)  # EI08 requires at least 62.5 us between the ten commands.
        reply = short_encoder_request(fd, command, .08)
        if isinstance(reply, bytes):
            last_reply = reply
    return last_reply


def position_count(reading):
    return reading["raw_whole_turns"] * COUNTS_PER_TURN + reading["single_turn"]


def stationary_encoder(fd, first):
    if "single_turn" not in first or first["alarm_flags"] & 0x05:
        return False
    origin = position_count(first)
    for _ in range(2):
        time.sleep(.075)
        current = encoder_read(fd)
        if "single_turn" not in current or current["alarm_flags"] & 0x05:
            return False
        delta = (position_count(current) - origin) % COUNTER_MODULUS
        if min(delta, COUNTER_MODULUS - delta) > 8:
            return False
    return True


def failed(message):
    return {"ok": False, "message": message}


def recover_encoder(fd):
    reply = reset_burst(fd, "recover")
    after = encoder_read(fd)
    if reply is None or "alarm_flags" not in after:
        return failed("故障复位回读未确认"), after
    if reply[1] or after["alarm_flags"]:
        return failed(f"复位后仍有状态或告警，SF=0x{reply[1]:02X}，ALMC=0x{after['alarm_flags']:02X}"), after
    return {"ok": True, "message": "编码器故障标志已清除"}, after


def save_zero_wrap(axis, shift):
    ZERO_WRAP_DIR.mkdir(mode=0o700, parents=True, exist_ok=True)
    with tempfile.NamedTemporaryFile(dir=ZERO_WRAP_DIR, mode="w", encoding="ascii", delete=False) as handle:
        path = Path(handle.name)
        try:
            handle.write(str(shift))
            handle.flush()
            os.fsync(handle.fileno())
            os.replace(path, ZERO_WRAP_DIR / axis)
        finally:
            path.unlink(missing_ok=True)


def display_encoder(axis, reading):
    if "turns" not in reading:
        return reading
    try:
        shift = int((ZERO_WRAP_DIR / axis).read_text(encoding="ascii"))
    except (OSError, ValueError):
        return reading
    if shift not in (-1, 1):
        return reading
    absolute = reading["turns"]
    return dict(reading, raw_turns=absolute, zero_wrap_shift=shift,
                turns=(absolute - shift + 32768) % 65536 - 32768)


def zero_encoder(fd, axis):
    reset_burst(fd, "zero_single")
    after_single = encoder_read(fd)
    if "single_turn" not in after_single:
        after_single = encoder_read(fd)
    single = after_single.get("single_turn")
    if single is None or min(single, COUNTS_PER_TURN - single) > ZERO_TOLERANCE_COUNTS:
        return failed("单圈归零未确认，请核对当前读数"), after_single

    save_zero_wrap(axis, 0)
    reset_burst(fd, "zero_turns")
    counts = short_encoder_request(fd, 0x8A)
    if not isinstance(counts, bytes):
        counts = short_encoder_request(fd, 0x8A)
    after = encoder_read(fd)
    if "single_turn" not in after:
        after = encoder_read(fd)
    # 8A verifies the hardware turn reset. The all-data frame can cross the phase boundary.
    if not isinstance(counts, bytes) or counts[2:5] != b"\0\0\0":
        return failed("单圈已归零，多圈归零未确认，请核对当前读数"), after
    if "turns" not in after:
        return failed("多圈已回读清零，位置仍有告警"), after
    shift = round(after["turns"])
    if abs(shift) > 1 or abs(after["turns"] - shift) > ZERO_TOLERANCE_COUNTS / COUNTS_PER_TURN:
        return failed("多圈已回读清零，随后的位置偏离零点，请核对读数"), after
    save_zero_wrap(axis, shift)
    message = "单圈和多圈硬件零点已回读确认"
    if shift:
        message += "，圈数显示已处理零点回绕"
    return {"ok": True, "message": message}, after


def encoder_action(axis, action):
    path = ENCODER_PORTS.get(axis)
    if path is None or action not in ("recover", "zero"):
        return failed("未知编码器或操作")
    pending = ENCODER_ACTIONS[axis]
    if not pending.acquire(blocking=False):
        return failed("该编码器已有操作正在执行")
    try:
        with PORT_LOCKS[path]:
            port = path.resolve().name
            with serial_port(path, 2500000) as fd:
                first = encoder_read(fd)
                if "single_turn" not in first:
                    return failed("编码器暂无有效回帧")
                if action == "zero" and not stationary_encoder(fd, first):
                    return failed("未确认编码器静止或单圈位置有效，请停稳后再归零")
                READINGS[axis] = time.monotonic(), {"status": "操作中", "port": port}
                try:
                    result, after = recover_encoder(fd) if action == "recover" else zero_encoder(fd, axis)
                except (OSError, termios.error) as error:
                    result, after = failed(f"操作中断，请核对编码器状态：{error}"), {"status": "回读未确认"}
                READINGS[axis] = time.monotonic(), dict(display_encoder(axis, after), port=port)
                return result
    except (OSError, termios.error, subprocess.SubprocessError) as error:
        return failed(str(error))
    finally:
        pending.release()


PORT_GROUPS = [(CLIMATE_PORT, 9600, {"climate1": 0x33, "climate2": 0x34})] + [
    (port, 2500000, {axis: None}) for axis, port in ENCODER_PORTS.items()
]
PORT_LOCKS = {path: Lock() for path, _, _ in PORT_GROUPS}


def read_group(path, baud, devices):
    results = {}
    try:
        with serial_port(path, baud) as fd:
            for key, address in devices.items():
                results[key] = display_encoder(key, encoder_read(fd)) if address is None else climate_read(fd, address)
    except (OSError, termios.error, subprocess.SubprocessError) as error:
        results.update({key: {"status": str(error)} for key in devices if key not in results})
    port = path.resolve().name
    return {key: dict(value, port=port) for key, value in results.items()}


def poll_group(path, baud, devices):
    while True:
        if sensors_paused():
            for key in devices:
                READINGS.pop(key, None)
            time.sleep(.2)
            continue
        started = time.monotonic()
        with PORT_LOCKS[path]:
            readings = read_group(path, baud, devices)
            stamp = time.monotonic()
            for key, value in readings.items():
                READINGS[key] = stamp, value
        time.sleep(max(.15, 1 - (stamp - started)))


def start():
    for path, baud, devices in PORT_GROUPS:
        Thread(target=poll_group, args=(path, baud, devices), daemon=True).start()


def sample(key):
    if sensors_paused():
        return {"status": PAUSED_STATUS}
    reading = READINGS.get(key)
    if reading is not None and time.monotonic() - reading[0] <= MAX_AGE:
        return reading[1]
    return {"status": "等待读取反馈"}
