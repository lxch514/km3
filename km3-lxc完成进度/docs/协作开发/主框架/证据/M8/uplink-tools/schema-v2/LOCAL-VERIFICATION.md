# M8 §三.5：显式受信规则目录 v2，本地验收

本文件保留 335 项规则目录验证历史。后续严格 timer 证明与 345 项验证见 `../timer-proof/LOCAL-VERIFICATION.md`，本处旧日志和哈希不改写。

本次根据现场目的目录权限拒绝的证据补齐正式工具；没有运行 SSH/ADB/现场 systemd/NM/udev/sysfs，
没有消费任何现场重试，没有 stage/commit，也没有更改原规则目录的属主或权限。
此前外部 v1 站点、327 项测试日志和代码哈希保留在上一层，未改写其历史记录。

持久站点 `schema_version=2` 必须显式给出 `udev_rules_dir`，仅允许 `/etc/udev/rules.d` 或 `/usr/lib/udev/rules.d`。
v1 仍固定使用 `/etc`。两个版本的 profile 字节、rule 内容、UUID 不变，v2 可仅改变规则文件路径。
正式工具在预检、锁内、安装之前检查整对目的文件及临时路径的所有祖先为真实 root:root 非组/其他可写目录；
目的文件必须为指定模式的单链接 root 普通文件，临时路径有任意既有条目均拒绝。
坏目录或临时路径在任何受管文件写入、timer 预约前即拒绝。

另检查 `/etc`、`/run`、`/usr/local/lib`、`/usr/lib` 四个 udev 搜索目录中所有未选位置的同名规则均不存在，
包含失效 symlink 与 mask，不读取这些条目的内容。
未选目录保留现有权限；现场的用户所属 `/etc/udev/rules.d` 因而不被修复或重新接管。
检查时不存在遮蔽文件并不能阻止目录拥有者以后添加它，也不能排除其他 root 规则改变设备属性；没有宣称完成 OS 策略加固。
默认不带站点的升级仍没有新增网络命令。带 v2 的升级只读核对原样保留，不 reload/rebind/改写规则。

新增八项离线测试覆盖：v1/v2 内容兼容、非法目录在 SSH 前拒绝、三个高优先级同名文件/失效 mask 拒绝、
任一所选祖先属主/权限/symlink 或临时文件拒绝、`/usr/lib` 升级及原 `/etc` 目录元数据保持、
坏目的目录在完整 provision 的任何命令前拒绝、写入后故障移除新 pair、看门狗通过同目录原子 replace 恢复 `/usr/lib` 目标。

最终原始命令与 rc：

```text
PYTHONDONTWRITEBYTECODE=1 python3 -B -m unittest discover -s tools/tests -v
Ran 335 tests in 21.638s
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
git diff --check -- <owned source/document files listed in checks.result.json>
exit_code=0
```

原始摘录在 `verification.log`，完整原始输出位于外部 `/home/zakiu/km3-artifacts/M8/uplink-tools/schema-v2/`。
此前 327 个测试方法全部保留，其 1166 处方法内断言 AST 全部未变；八项新测试增加 42 处断言。
按完整测试文件统计，断言由 1184 增至 1226。仅一个旧方法补了 fixture 目录创建与 root 元数据模拟，
以满足新提前守卫，未删除或修改原断言；细节见 `assertion-preservation.json`。

新真实持久站点仅保留在外部 `site-root-rules.json`，mode 0600，SHA256：
`076b204a512809fa7cfb4a012160856ebb6fe1a6fb87dc3fc040bf984fefc275`。
旧 `site.json` 的 SHA256 仍为 `9a6a11b3386c8f7315f2df889b21888692cc42b296abeba4054e1e1d15b5c724`。
使用最终冻结 renderer SHA256 `75417f8261b13bab1c1fafcae754120a8aa5e11f57eead5eb061eb53d00f7b24`
和最终外部恢复 site，确认正式 helper 的两个文件路径、字节与 UUID 完全相同。
仓库只收录 `field-render-match.sha256.json` 哈希证明，没有实际站点字段值。

十一份源码/文档哈希列于 `source-sha256.json`。共享 helper 仍内嵌进 SSH 源码并受 manifest SHA 绑定；
实测 shell 引用后的远端命令长度为 deploy 84542、provision 54580 字节，低于单参数 131072 字节限制，
没有为此运行 SSH。临时 fake-board/模块目录由测试清理，仅保留明确证据。
现场最终恢复、重启和断电持久性仍由现场流程验收，本地测试不代替这些结果。
