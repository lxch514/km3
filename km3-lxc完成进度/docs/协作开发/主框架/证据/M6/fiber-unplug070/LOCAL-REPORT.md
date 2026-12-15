# 070 本地准备记录

仅修改 tools/testing/fiber-unplug070/ 与本证据目录。未进行 ADB/SSH/网络、用户通信、硬件操作或远端 cleanup；未访问 harness，未扫描仓库根目录。工具保持默认关闭，等待主会话独立验收、最终 binding 和两次分别签发的 GO。

第一次测试：

`PYTHONDONTWRITEBYTECODE=1 python3 -m unittest discover -s tools/testing/fiber-unplug070 -p 'test_*.py' -v`

退出码 1：Ran 13 tests；FAILED (errors=1)。离线 channelLabel 与 freshnessLabel 均以“离线 · ”开头，头部候选计数错误。已明确排除 channel enum 后重跑原有全部测试，退出码 0：Ran 13 tests；OK。随后补入 Control 初始页单次导航 fixture、强化卡片字段来源守卫，最终命令同上，退出码 0：Ran 14 tests；OK。完整最终输出见 local-tests.txt。

尚未发生：任何实际阶段、物理拔插确认、B 急停、在途未知结果、1Hz 和硬件接受。没有创建实际 stage marker、phase、receipt；测试临时文件均由 TemporaryDirectory 清理，无 pycache 产物。无需设备 cleanup。

## 主会话复核后两项收口

原 14-test 日志与原始 freeze 已另外以 initial-14-tests.txt、initial-14-freeze.json 固定保留，local-tests.txt 未覆盖。未完成的实际 073 记录由主会话保留，本工具 unplug prerequisite 键改为通用 trace_a；主会话可据最新通过的实际 A 追踪证明签发精确 path/hash。

三次目标通道新鲜观测后，新增 POST_IDENTITY 完整只读核对（设备属性、task74、UID、PID、安装 APK 路径/hash、policy），然后 FINAL_CONFIRMATION 再读取已知状态页并确认目标通道仍为 FRESH/age0–2。两处任何守卫失败都不写 VERIFIED 阶段，锁死之后无后续设备操作。原有 120 秒观察预算同样约束这两步。receipt 分开记录原三次 target_samples、post_identity_verified 和 final_confirmation。

本地全工具测试仅执行一次，命令同上，rc=0，Ran 19 tests in 0.066s，OK。新增五项分别覆盖：完整后身份成功、三次 B 后 PID 改变立即拒绝且后续零调用、后身份或最终页密码/外来/未知锁死、最终目标/新鲜度失效、通用 trace_a 示例键。完整工具返回转录见 postidentity-tests.txt。新旧精确 SHA 与变更项见 finalization-delta.json。

plan 仍关闭且 bindings=null。无 ADB、SSH、GO、实际 stage marker 或远端 cleanup；本地测试临时目录已清理。
