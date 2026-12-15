# 正式 B/C 正向 001：已停止，未发送命令

唯一在线目标 `km3 robot`（`km3-test-17362708709642891524`）的“进入设备”点击一次后，前台仍为 `MainActivity`，但内存 UI 解析检测到 `password=true`。按授权停止条件立即停止。该页面的原始 XML、节点和截图均未落盘；没有再次导航、登录或采集。不能据此判定服务端登录失败原因。

`command_id=null`，发送点击 **0 次**，目标选择点击 **1 次**；预期但未发送的参数是 `thruster.set_output`，`target_id="thruster.left"`，`output_percent="1"`。未创建 issued marker，未出现 ACK/RESULT 或终态。没有把未执行步骤计为通过。

此前已现场核对 G30 精确身份、两 APK 路径/哈希、公开 policy 哈希和冻结 UI 源码；设置页正式 key_id 与本机签名自检已通过，服务器地址正确，direct host/port 为空。设备卡唯一且显示服务器在线。公开截图和白名单节点均在本目录。

板端只读快照 `board-before-003.json`：精确 config SHA 符合预期；实例 1=`thruster.left/mock_thruster/m5-software`，实例 2=`climb.main/mock_climber/m5-software`；`bus.mock` 唯一 `software:m5/software`，`network.sync_enabled=false`；信任 SHA 与唯一正式 key 符合预期；观察器 SHA/owner/root:999/0550/nlink1 正确，状态端点符合。core/RT/video/CAN PID 分别 5803/1207/2221/0，四单元 active/enabled，CAN0/CAN1 四项 TX 均 0。

尚未执行 IPC 前/后各 3 样本窗口，因此 submit/dispatch/stop 的单位窗口与增量 **unknown**，不能写成 0。尚未观察选中设备的新鲜状态、boot/seq/targets 三个新 source 样本；1 Hz 严格量测、ACK 来源、服务器关联均 pending。停止后没有再访问 G30/板端，故 post-snapshot 差异 unknown。

两次早期只读快照失败保留：首次新脚本错误假设 `buses`（实际是 `bus`）；第二次过宽 SYNC 字段匹配误纳入周期/COB-ID/签名前同步要求。仅修正本目录脚本，第三次正确精确字段守卫通过，未写板端文件或配置。

每条远端/ADB argv、UTC、rc 和可公开 stdout/stderr 在 `*.command.json`；UI/XML/系统 dump 使用内存解析，receipt 明示未保存 raw，公开节点另存。`stopped-report.json` 汇总实际执行与缺口。phase.lock 已释放并保留原文件；没有新增持久进程、远端文件或清理事项。未修改业务源码、旧工具/证据、正式配置/服务/网络/信任/用户/Keystore；未安装 APK，未登录、读取凭据、私钥或会话，未接 A 或命令 IPC、未发送物理帧。
