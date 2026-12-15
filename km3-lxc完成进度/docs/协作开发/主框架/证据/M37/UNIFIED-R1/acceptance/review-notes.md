# 统一 TS 输出角度验收辅助脚本（待 Root 审核）

本目录只交付候选脚本、离线假后端测试和证据。没有连接板卡、创建 CAN socket、加载真实 DSO、执行电机动作、构建或部署。`pins.PENDING.json` 所有新包/脚本 SHA 均未填写，真实入口会拒绝这些占位值；Root 完成包和脚本审核后再冻结真实 pins。

## 调用边界

`unified_ts_acceptance.py` 从精确版本目录的 `tools/` 导入 `lift_bench.ts_owner.TsOwner`、`lift_bench.unified_config.read_config(models=(2,))` 与 `ts5009_bench.abi.Backend`，创建一次 `require_output_motion=True` 的 TS 后端，所有 ABI 方法均在该唯一 owner 线程内执行。不会导入 A/B ABI、调用 USB 发现、打开 A/B DSO；若初始 maps 未加载 A/B/LYS/libusb，则每次公开观察和正常退出仍要求这些库未加载。禁写 Python 字节码，避免导入时改变已审核安装目录。

辅助 owner 子类只增加显式排队刷新并停用后台普通轮询，初始 Full 仍由 owner 完成。每个原生方法和所有快照均保存返回码、异常与原生 tx_audit；配置的 native 日志另写本次 evidence/native。Python 不编码协议、不把输出角度换成电机/raw 命令，也不计算运动预算；原生负责量化、减速比、方向、单次/累计预算和目标稳定判断。Python 仅比较已发布的原始位置观察差与原生发布容差，作为独立停止观察，不创建 raw 位移命令。

## 本轮固定动作

显式节点顺序 1、3；配置 36:1、正向；状态 profile 00/30。先取得两台全部新鲜 Full 原位置、原生 `origin_output_degrees` 和原抱闸；期待节点1释放、节点3刹住。初态未知/故障只 STOP；初始关闭的节点跳过，不发 Run，整体验收退出2。

每台先独立两次 Safety 确认停止。若刹住，仅在该确认后排队 action4、confirmation1 放闸。随后一次相对 `+1.0` 输出度、速度 `100.0` 输出度/s；等原生 motion_active 经新鲜两周期目标与稳定规则降为 false，最长20秒/400次 Safety；再显式 STOP，并用晚于 STOP 完成的两次独立 Safety 观察确认停止（最长5秒/100次，忽略旧运动目标）。随后仅一次绝对移动至最初原生 `origin_output_degrees`，同速、同观察规则。没有失败后的自动回原点、追加调整、重试、Run、复位、PID、零点或电源操作。有限越过目标本身不构成故障，保留测得 raw/速度并继续由原生判断。

正常全部完成后才调用 Close/destroy；以原生真实退出报告中的 `result`、`bus_close_error` 和每台停止、位置、原抱闸、运行态恢复字段判断。若动作/刷新/STOP/观察未知，先锁止普通队列、逐台 best-effort STOP 全部配置节点；其后只读缓存/审计，不做普通刷新或 Close/destroy。进程通过 os._exit(nonzero) 结束，由 OS 释放 fd，物理结果明确保留未知。正常 Close 本身失败会保留实际 Close 调用与报告，不第二次 Close。证据写入失败也不能阻止 STOP 尝试。

Runner 总预算150秒（参数硬上界180秒），单个 Future5秒、正常 Close10秒且调用前保留10秒余量、故障 STOP-all5秒；原生请求 timeout 配置必须<=200ms。入口另设155秒信号闸门，捕获信号走同一故障停止路径。Root 仍应在外层用有限执行超时，保证进程被外部故障阻塞时能留存原始退出状态。

## 预检及外部抓包衔接

入口核对固定 SBC3588/aarch64、serial/boot、保护配置 SHA、can.env 不存在、stable 链接和精确版本路径。逐项验证 manifest 文件/别名、SHA256SUMS、来源/API、配置与 TS DSO SHA；TS SONAME 别名必须在 manifest 中，最终指向同目录树内有回执的真实文件。can1 必须 UP、1Mbps、sample point .75、ERROR-ACTIVE、berr0；全部六接收表 can1/any 监听为空。所有 RX/TX 错误/丢弃等计数及 CAN info_xstats 必须匹配 Root pins 的基线，包计数不得回退。

可选配对参数 `--ready-file <evidence>/ready.json --continue-file <evidence>/continue` 在上述预检/配置完成后、任何 native create 之前发布原子完整 ready JSON，最多等10秒。Root 外层等 ready，再启动一次方向明确的 candump 并核对 PID/argv，最后 touch 空白普通 continue 文件。该文件只是进程编排闸门，不代表用户授权。helper 不启动 candump。超时、已有 token 或符号链接都在创建 owner 前退出；未指定两参数则不等待，不假设已有外部抓包。

## 来源与离线验证

退出字段形状同时核对当前 `device/tools/ts5009_bench/ts5009_bench.cpp` Session::Close 和 `PRACTICAL-R1/actual-final/remote-evidence/summary.json` 的实际 `exit.exit`。小型原始形状摘录及来源 SHA 见 `native-close-shape.reference.json`。can1 基线来自 `PRACTICAL-R1/final-os/summary.json`（同 boot，TX/RX2435，计数0），来源 SHA 与完整 can1 行见 `can1-baseline.reference.json`；这是历史基线，执行前仍须 Root 复核现场并冻结 pins。

已执行命令、原始 stdout/stderr、退出码与脚本/测试 SHA 在 `offline-check-receipt.json`。16 个离线测试覆盖成功 Close、单 owner/精确输出 API 参数、放闸时序、有限越过目标、故障 STOP-all、不刷新/回位/Close、停止失败后其他节点仍尝试、证据写入失败、关闭初态跳过、有限超时、pending pins 拒绝、真实退出字段、SONAME 链及篡改拒绝、全部错误/丢弃计数和抓包前闸门。

剩余边界：真实新包尚未填写 pins；没有本轮实物运动/抱闸/负载/机械精度验收；外层 can0/services/protected 前后守卫和独立方向抓包由 Root 负责。脚本当前是待审结果，不能据离线测试声称实物通过。
