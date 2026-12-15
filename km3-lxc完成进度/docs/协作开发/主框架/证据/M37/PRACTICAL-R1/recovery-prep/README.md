# 历史物理位置恢复准备助手

仅恢复固定历史物理状态：node1 `-40053raw / Released`，node3 `204274raw / Applied`。只调用冻结 C ABI；不写软件原点、不使用 `RETURN_ORIGIN`、不读写参数、不发使能/复位、不自动重试。精确新包 pins 已按 Root 独立 review 提供的 source/lib/manifest/config/install 冻结，见 `frozen-pins.json`。任何 PENDING、不完整或不匹配 pins 均在真实入口执行 OS 命令前拒绝。

`physical_acceptance.py` 保留 reviewed follow-on 的 Runner 方法、CaptureGuard、package、OS 身份和外层强制退出逻辑；唯一工作流由相邻 hash 冻结的 `recovery_sequence.py` 注入。`fake_peer_reference.py` 是原 87-case 测试文件的逐字节副本，仅供本目录 focused tests 导入模拟 peer；不会自行执行那些测试或加载真实后端。

先新建 readonly 会话，Full 读取两节点、确认新鲜 error0、motor enabled/known、速度≤20dps且 motion inactive，再完成零控制写 Close。两节点历史目标必须都落在该次 readonly 位置±36000raw内，否则创建控制会话前拒绝。控制配置沿用原100000raw/节点、200000raw总量及 C++ 总预算，默认 overspeed 200%瞬时或120%持续200ms。目标和实际观察包络不代表已测机械限位。

逐节点最多三段，每段 fresh plan 后只发 `JOG(delta)`，单段≤17900raw、3600dps、5s deadline，每节点所有普通 API 合计≤20s。计算 delta 直接使用固定历史 raw 目标减新鲜 raw 位置。每段先确认 fresh、安全、inactive/stationary；每段完成后重新读剩余距离；不根据 ACK 推断到达。仅在有位移且当前 Applied 时为位移释放抱闸。最终两次 fresh 稳定≤100raw/≤20dps、显式 STOP、再次 fresh 稳定，按需恢复历史抱闸；抱闸变化沿用 ACK + 独立8C10与被动捕获 gate，随后分隔观察。最后重新 Full 验证两节点 raw目标、抱闸、error0、motor_state 未变。

**成功也故意不调用 control Close/Destroy。** 新恢复会话的 origin/原始抱闸是本次启动时状态，正常 Close 可能撤销历史恢复。成功记录 `intentional_control_session_exit=true`，保留明确 STOP 和最终反馈后由 `os._exit` 关闭文件描述符。该行为不声称 Close 恢复验收，也不声称断电或物理急停。任何异常先 STOP 两台，随后仅 pure Snapshot/证据与 OS 退出；不得补做普通 IO/抱闸/Close。

真实入口仍保留 Root OS guard、包字节验证、独占监听前置检查、被动 candump、独立 RX 对应和 OS 后置检查；退出前存在本进程订阅会明确记录。**Root 必须在进程退出后独立进行 OS-only 零监听检查，并确认恢复成功证据，再启动 acceptance-final。** 两台 J6 既往途中 STOP 后越过目标的事实仍是“目标前停止实测未达成”，本恢复助手不覆盖或重新分类该证据。

离线验证：`PYTHONDONTWRITEBYTECODE=1 python3 -m unittest discover -s docs/协作开发/主框架/证据/M37/PRACTICAL-R1/recovery-prep -p test_recovery.py -v`。离线 fake 不构成实机验收。Root 提供的最近 readonly `-29694 / 205291raw` 仅是该时点事实；真实运行必须使用本次新读取，不能把它当当前值。
