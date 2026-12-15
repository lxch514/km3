#!/bin/sh
# /root/test 八个独立测试程序的 tmux 外壳：启动/停止/发送命令/总览，不改动各模块程序。

set -u

SESSION="km3test"
BASE="/root/test"
MODULES="gyro relay pmp im57 p65 ts5009 hobbywing l7p"
SENSOR_CONTROL_DIR="${KM3_SENSOR_CONTROL_DIR:-/run/km3-test-sensors}"

has_session() { tmux has-session -t "$SESSION" 2>/dev/null; }

has_window() {
    has_session || return 1
    tmux list-windows -t "$SESSION" -F '#{window_name}' 2>/dev/null | grep -qx "$1"
}

program_running() {
    mod="$1"
    has_window "$mod" || return 1
    exe=$(exe_for "$mod") || return 1
    cmd=$(tmux display-message -p -t "$SESSION:$mod" '#{pane_current_command}' 2>/dev/null | sed 's#^.*/##')
    [ "$cmd" = "$exe" ]
}

ensure_session() {
    command -v tmux >/dev/null 2>&1 || { echo "错误：未安装 tmux，请先 apt-get install -y tmux" >&2; exit 1; }
    has_session || tmux new-session -d -s "$SESSION" -n shell -c "$BASE"
    tmux set-option -g mouse on 2>/dev/null || true
}

exe_for() {
    case "$1" in
        gyro)      echo wtgahrs02a_attitude_logger ;;
        relay)     echo relay_brush ;;
        pmp)       echo pmp4010_lift_test ;;
        im57)      echo im57ec20_step_test ;;
        p65)       echo p65max_lift_test ;;
        ts5009)    echo ts5009_group_test ;;
        hobbywing) echo hobbywing_can ;;
        l7p)       echo l7p_winder ;;
        *) return 1 ;;
    esac
}

# 各模块启动时附加的参数
start_args() {
    case "$1" in
        gyro)      echo "--web-sensors" ;;
        hobbywing) echo "can0 --live 0x01" ;;
        *) echo "" ;;
    esac
}

help() {
    cat <<'EOF'
用法：./km3_tui.sh <命令> [参数]

命令：
  prep                  停整机服务并拉起 CAN0/CAN1 为 1M（调 bring_up_can.sh）
  init                  创建 tmux 会话 km3test（不启动任何模块）
  start <模块|all>      在独立窗口启动测试程序
  stop  <模块|all>      停止指定模块；all 同时暂停网页传感器轮询，释放串口
  send  <模块> "命令"   向该模块窗口发送一行菜单命令
  list                  列出模块、程序和当前状态
  watch / attach        打开总览窗口并接入会话（Ctrl-b d 退出接入）
  kill                  结束整个 tmux 会话
  help                  显示本帮助

模块名：gyro relay pmp im57 p65 ts5009 hobbywing l7p

示例：
  ./km3_tui.sh prep
  ./km3_tui.sh init
  ./km3_tui.sh start gyro
  ./km3_tui.sh start pmp
  ./km3_tui.sh send pmp "1 5 20"
  ./km3_tui.sh send pmp "8 3 +5 20"
  ./km3_tui.sh send pmp "5"
  ./km3_tui.sh watch
  ./km3_tui.sh stop all

pmp、im57、p65 通过同一个六叶树后台同时在线。已有独占式测试须先正常退出。
      继电器已改为 /dev/ttyUSB1，与陀螺仪 /dev/ttyS3 不冲突。
      hobbywing 启动即 can0 --live 0x01；改油门用 send hobbywing "2000 2000 0 0"。
      stop 会先发 0（菜单模块）或 stop（风机、陀螺仪发 Ctrl+C），让程序自己停，再关窗口。
EOF
}

prep() {
    echo "===== 停止整机服务 ====="
    systemctl stop km3-rt-controller.service km3-core.service km3-video.service km3-lift-field-capture.service km3-can.service
    echo "===== 拉起 CAN ====="
    "$BASE/bring_up_can.sh"
}

init_session() {
    ensure_session
    echo "tmux 会话 $SESSION 已就绪；模块尚未启动。"
    echo "用 ./km3_tui.sh list 查看模块，用 ./km3_tui.sh start <模块> 启动。"
}

ensure_shared_lys() (
    run_dir=/run/km3-lys-test
    umask 077
    mkdir -p "$run_dir" || exit 1
    exec 9>"$run_dir/launch.lock" || exit 1
    flock -w 8 9 || { echo "等待共享六叶树启动超时" >&2; exit 1; }
    if "$BASE/lys_test_gateway" --check >/dev/null 2>&1; then
        exit 0
    fi
    nohup "$BASE/lys_test_gateway" 9>&- </dev/null >"$run_dir/gateway.log" 2>&1 &
    gateway_pid=$!
    for attempt in $(seq 1 40); do
        if "$BASE/lys_test_gateway" --check >/dev/null 2>&1; then
            exit 0
        fi
        kill -0 "$gateway_pid" 2>/dev/null || break
        sleep 0.15
    done
    echo "共享六叶树启动失败。请先退出旧版独占测试或正在占用六叶树的主程序。" >&2
    tail -n 8 "$run_dir/gateway.log" >&2
    exit 1
)

start_one() {
    mod="$1"
    exe=$(exe_for "$mod") || { echo "未知模块：$mod" >&2; return 1; }
    ensure_session
    if [ "$mod" = "gyro" ]; then
        rm -f -- "$SENSOR_CONTROL_DIR/paused" || return 1
    fi
    if program_running "$mod"; then
        echo "$mod 已启动，无需重复启动"
        return 0
    fi
    shared_prefix=
    case "$mod" in
        pmp|im57|p65)
            ensure_shared_lys || return 1
            shared_prefix="KM3_LYS_CAN_SOCKET=/run/km3-lys-test/can.sock "
            ;;
    esac
    if has_window "$mod"; then
        tmux kill-window -t "$SESSION:$mod" 2>/dev/null || true
    fi
    tmux new-window -t "$SESSION" -n "$mod" -c "$BASE"
    sleep 1
    travel_prefix=
    case "$mod" in
        im57|pmp|ts5009) travel_prefix="KM3_TEST_TRAVEL_DIR=/run/km3-test-travel " ;;
    esac
    tmux send-keys -t "$SESSION:$mod" "$shared_prefix$travel_prefix./$exe $(start_args "$mod")" C-m
    echo "已启动 $mod -> ./$exe $(start_args "$mod")"
}

stop_one() {
    mod="$1"
    exe_for "$mod" >/dev/null || { echo "未知模块：$mod" >&2; return 1; }
    if ! has_window "$mod"; then
        echo "$mod 未运行"
        return 0
    fi
    # 先让程序自己停下来，再关窗口
    case "$mod" in
        hobbywing)
            if program_running hobbywing; then
                tmux send-keys -t "$SESSION:$mod" "stop" C-m
                sleep 6
            fi
            ;;
        gyro)
            if program_running gyro; then
                tmux send-keys -t "$SESSION:$mod" C-c
                for attempt in $(seq 1 30); do
                    program_running gyro || break
                    sleep 0.2
                done
                if program_running gyro; then
                    echo "传感器采集进程尚未退出，串口未确认释放。" >&2
                    return 1
                fi
            fi
            ;;
        pmp|im57|p65)
            if program_running "$mod"; then
                tmux send-keys -t "$SESSION:$mod" "0" C-m
                for attempt in $(seq 1 30); do
                    program_running "$mod" || break
                    sleep 0.2
                done
                if program_running "$mod"; then
                    echo "$mod 仍在执行停止或清理，保留测试窗口。" >&2
                    return 1
                fi
            fi
            ;;
        *)
            if program_running "$mod"; then
                tmux send-keys -t "$SESSION:$mod" "0" C-m
                sleep 2
            fi
            ;;
    esac
    if has_window "$mod"; then
        tmux kill-window -t "$SESSION:$mod" 2>/dev/null || true
    fi
    echo "已停止 $mod"
}

stop_all() {
    status=0
    paused=0
    if mkdir -p -m 700 "$SENSOR_CONTROL_DIR" && : > "$SENSOR_CONTROL_DIR/paused"; then
        paused=1
    else
        echo "无法暂停网页传感器轮询。" >&2
        status=1
    fi

    for x in $MODULES; do stop_one "$x" || status=1; done
    has_window summary && tmux kill-window -t "$SESSION:summary" 2>/dev/null || true

    if [ "$paused" -eq 1 ]; then
        if flock -w 8 "$SENSOR_CONTROL_DIR/serial.lock" true; then
            echo "网页传感器采集已暂停，网页使用的串口已释放。"
        else
            echo "网页传感器串口仍有操作未结束，未确认释放。" >&2
            status=1
        fi
    fi
    return "$status"
}

list_modules() {
    ensure_session
    printf "%-12s %-30s %s\n" "模块" "程序" "状态"
    for m in $MODULES; do
        if program_running "$m"; then state="运行中"; elif has_window "$m"; then state="窗口残留"; else state="未启动"; fi
        printf "%-12s %-30s %s\n" "$m" "$(exe_for "$m")" "$state"
    done
}

send_command() {
    mod="$1"
    shift
    exe_for "$mod" >/dev/null || { echo "未知模块：$mod" >&2; return 1; }
    if ! program_running "$mod"; then
        echo "模块 $mod 未运行或已退出，命令未发送。请先启动模块。" >&2
        return 1
    fi
    cmd="$*"
    [ -n "$cmd" ] || { echo "缺少要发送的命令" >&2; return 1; }
    tmux send-keys -t "$SESSION:$mod" -l -- "$cmd" \; send-keys -t "$SESSION:$mod" C-m || return 1
    echo "已向 $mod 发送：$cmd"
}

open_watch() {
    ensure_session
    if ! has_window summary; then
        tmux new-window -t "$SESSION" -n summary -c "$BASE"
        tmux send-keys -t "$SESSION:summary" \
            "while true; do clear; for m in $MODULES; do echo '===== '\$m' ====='; tmux capture-pane -p -S - -t '$SESSION:'\$m 2>/dev/null | grep -v '^$' | tail -n 6; echo; done; sleep 1; done" C-m
    fi
    tmux select-window -t "$SESSION:summary"
    tmux attach-session -t "$SESSION"
}

case "${1:-help}" in
    prep)
        prep
        ;;
    init)
        init_session
        ;;
    start)
        shift
        [ $# -gt 0 ] || { echo "用法：./km3_tui.sh start <模块|all>" >&2; exit 2; }
        for m in "$@"; do
            if [ "$m" = "all" ]; then
                for x in $MODULES; do start_one "$x" || true; done
            else
                start_one "$m" || true
            fi
        done
        ;;
    stop)
        shift
        [ $# -gt 0 ] || { echo "用法：./km3_tui.sh stop <模块|all>" >&2; exit 2; }
        if [ "$1" = "all" ]; then
            stop_all
        else
            for m in "$@"; do stop_one "$m"; done
        fi
        ;;
    send)
        mod="${2:-}"
        if [ $# -ge 2 ]; then shift 2; else shift $#; fi
        [ -n "$mod" ] || { echo "用法：./km3_tui.sh send <模块> \"命令\"" >&2; exit 2; }
        send_command "$mod" "$@"
        ;;
    list)
        list_modules
        ;;
    watch|attach)
        open_watch
        ;;
    kill)
        tmux kill-session -t "$SESSION" 2>/dev/null || true
        echo "已结束会话 $SESSION"
        ;;
    help|-h|--help)
        help
        ;;
    *)
        echo "未知命令：$1" >&2
        help
        exit 2
        ;;
esac
