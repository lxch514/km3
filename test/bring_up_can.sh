#!/bin/sh
# /root/test 硬件测试前：把 CAN0/CAN1 拉到 1Mbps，并检查六叶树 USBCANFD-2 两个通道的使用条件。

BITRATE=1000000
IFACES="can0 can1"
USB_ID="3068:0009"
SDK_HEADER="/root/km3/device/vendor/lys-sdk/include/lyscan.h"
SDK_LIB="/root/km3/device/vendor/lys-sdk/lib/liblyscan.so"
LOCK_DIR="/data/km3/hwtools/lys-ownership"
GATEWAY="/root/test/lys_test_gateway"
TUI="/root/test/km3_tui.sh"

echo "===== KM3 硬件服务检查 ====="
active=""
for unit in km3-rt-controller.service km3-core.service km3-lift-field-capture.service; do
    state=$(systemctl is-active "$unit" 2>/dev/null || true)
    case "$state" in
        active|activating) active="$active $unit" ;;
    esac
done
if [ -n "$active" ]; then
    echo "警告：整机服务仍在运行：$active"
    echo "      请先执行 README.md 里的停止命令，避免占用 CAN、串口或六叶树模块。"
else
    echo "未发现运行中的 KM3 硬件服务"
fi

echo
echo "===== 板载 CAN0/CAN1 配置为 ${BITRATE}bps ====="
wait_for_iface() {
    n=0
    while [ "$n" -lt 80 ]; do
        ip link show "$1" >/dev/null 2>&1 && return 0
        n=$((n + 1))
        sleep 0.25
    done
    return 1
}

rc=0
for iface in $IFACES; do
    if ! wait_for_iface "$iface"; then
        echo "错误：等待 20 秒后接口 $iface 仍不存在" >&2
        rc=1
        continue
    fi
    ip link set "$iface" down 2>/dev/null || true
    if ip link set "$iface" type can bitrate "$BITRATE" restart-ms 100 && ip link set "$iface" up; then
        echo "已拉起 $iface @ ${BITRATE}bps restart-ms=100"
        ip -details link show "$iface" | sed -n '1,5p'
    else
        echo "错误：$iface 配置失败" >&2
        rc=1
    fi
done

echo
echo "===== 六叶树 USBCANFD-2 两个通道 ====="
if lsusb 2>/dev/null | grep -qi "$USB_ID"; then
    echo "已识别到六叶树 USBCANFD（USB ID $USB_ID）"
else
    echo "警告：未识别到六叶树 USBCANFD（USB ID $USB_ID）"
fi
if [ -r "$SDK_HEADER" ] && [ -r "$SDK_LIB" ]; then
    echo "SDK 头文件与动态库存在"
else
    echo "警告：SDK 头文件或动态库缺失，测试程序可能无法编译/运行"
fi

echo "ch0：P65MAX-S，CAN FD 仲裁段 1Mbps / 数据段 5Mbps"
echo "ch1：PMP4010 / IM57EC20，经典 CAN 1Mbps"
echo "说明：六叶树两个 CAN 不是 Linux 网络接口，不能用 ip link 配置；本脚本负责识别与占用检查，速率在对应程序打开通道时设置。"

if [ -x "$GATEWAY" ] && "$GATEWAY" --check >/dev/null 2>&1; then
    shared_ready=1
else
    shared_ready=0
fi

if command -v fuser >/dev/null 2>&1; then
    for lock in p65max-ch0.lock pmp4010-ch1.lock; do
        path="$LOCK_DIR/$lock"
        owners=
        if [ -e "$path" ]; then
            owners=$(fuser "$path" 2>/dev/null || true)
        fi
        set -- $owners
        if [ "$#" -eq 0 ]; then
            echo "$lock 空闲"
        elif [ "$#" -eq 1 ] && [ "$shared_ready" -eq 1 ] &&
             [ "$(readlink "/proc/$1/exe" 2>/dev/null)" = "$GATEWAY" ]; then
            echo "$lock 由共享后台 lys_test_gateway（PID $1）持有，属于正常共用。"
        else
            echo "警告：$path 被其他程序占用，或共享后台无响应："
            fuser -v "$path" 2>&1 || true
        fi
    done
fi

echo
if [ "$rc" -eq 0 ]; then
    echo "CAN0/CAN1 已就绪。通过 WebUI 启动测试时，共享后台会自动设置六叶树通道。"
else
    echo "部分 CAN 接口配置失败，请检查上面的错误信息。"
fi

echo
echo "===== 启动陀螺仪、超声波和液压采集 ====="
start_sensor_collector() {
    [ -x "$TUI" ] || return 1
    "$TUI" start gyro || return 1

    for attempt in 1 2 3 4 5 6 7 8 9 10; do
        cmd=$(tmux display-message -p -t km3test:gyro '#{pane_current_command}' 2>/dev/null)
        case "${cmd##*/}" in
            wtgahrs02a_attitude_logger)
                echo "传感器采集程序已运行"
                return 0
                ;;
        esac
        sleep 0.25
    done

    tmux capture-pane -p -J -t km3test:gyro -S -12 >&2 || true
    return 1
}

if ! start_sensor_collector; then
    echo "错误：传感器采集程序启动失败，请查看上面的启动输出。" >&2
    rc=1
fi
exit "$rc"
