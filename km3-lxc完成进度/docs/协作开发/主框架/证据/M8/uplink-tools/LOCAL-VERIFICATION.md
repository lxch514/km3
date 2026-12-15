# M8 §三.5：持久备份上行工具，本地验收

本文件保留最初 v1/327 项验证的历史证据。当前规则目录 v2 与 335 项验证见 `schema-v2/LOCAL-VERIFICATION.md`；旧站点与旧日志均保留。

范围为 provision/deploy 四个入口、共享 helper、合成站点模板、22 项新增离线测试及工具/部署说明。
没有执行 SSH、ADB、curl、NM、udev、sysfs、板端 systemd 或硬件动作；测试中的外部命令均为 fake runner。
没有 stage、commit、改动冻结网络恢复文件或访问受保护目录。

`--backup-uplink-site` 严格读取检出外的持久 JSON，未知/缺失/重复字段、非法 USB/接口/URL/优先级均拒绝。
`expected_serial` 是长期板卡身份；每次操作的 serial/boot/plan 守卫保持独立。
deploy 只精确核对并保留现有 NM/udev 文件和活动 UUID/默认路由；省略参数不增加网络命令，也不删除已有配置。
provision 生成缺失的完整 pair，在原直连事务最后一次 NM reload 后安装；已有 pair 只校验，不改写，部分缺失/漂移拒绝。
当前 MM 所有权的一次性交接必须由独立审查、带自动回滚的现场恢复事务完成。

共享 helper 在主机拼接入 SSH 的 `python -c` 源码，先显式注册 `sys.modules`，无板端模块安装或搜索路径依赖。
isolated Python (`-I`, cwd `/`) 的子进程验证了精确源码 SHA256；当前 package manifest 还绑定 helper SHA，板端安装前拒绝不一致。
provision 的自动回滚先预约并核验 timer/deadline/ExecStart，随后才进入任何受管文件写入。
看门狗只终止本次 writer/命令子进程，恢复本次已备份文件的字节、uid/gid/mode 和不存在状态、原目录权限及原直连 UUID。
仅在本次新建备份 UUID 确实活动时才停止它；不修改其他 profile、密钥、信任表或 replay/latch。
timer 验证失败的完整 fake-board 测试还核对原文件 inode/mtime 完全未变。

真实字段保持在外部 `/home/zakiu/km3-artifacts/M8/uplink-tools/site.json`，权限 0600。
由原外部恢复 site 选取持久字段生成，未把实际字段值复制入仓库。
生产 renderer 与冻结 renderer 在合成样例和这份真实外部站点上，两份输出字节、稳定 UUID 都完全一致。
本目录只保留 SHA256 证明，见 `field-render-match.sha256.json`；外部详证为 `field-render-match.json`。

最终原始命令与 rc：

```text
PYTHONDONTWRITEBYTECODE=1 python3 -B -m unittest discover -s tools/tests -v
Ran 327 tests in 20.953s
OK
exit_code=0

bash tools/check-docs.sh
exit_code=0
bash -n tools/deploy_board.sh
exit_code=0
python3 -B tools/deploy_board.py --help
exit_code=0
python3 -B tools/provision_board.py --help
exit_code=0
git diff --check -- <nine owned source/document files>
exit_code=0
```

完整命令数组见 `checks.result.json`。`verification.log` 保留新增测试和总数的原始输出摘录及完整 docs/syntax/diff 输出。
完整最终 tools 原始输出、两次之前的全套运行（325、327）及 help 输出保留在外部 artifact 目录；
开发期间的失败与修正记录见 `retry-history.json`，不把失败重试改写为首次全绿。

基线 `d1027211a5aa023da0dc06e8a484209f96610368` 的 18 个既有 tools 测试文件，
305 个测试、1083 处断言全部保持，逐文件完整 AST 与基线完全一致；另新增 22 个测试。
逐文件 AST 哈希、计数与新增方法名见 `assertion-preservation.json`；本次九份源码/文档 SHA256 见 `source-sha256.json`。

临时 fake-board、isolated-module 和编译探针目录由测试自身清理。仅有明确的仓库文本证据及外部 artifacts 被保留。
未执行现场工具部署或真实 NM/udev/回滚 timer 验收；也未实测重启、断电或重新枚举后的持续连接。
这些属于现场恢复和最终部署验收的后续证据，不能用本地 fake 测试代替。
