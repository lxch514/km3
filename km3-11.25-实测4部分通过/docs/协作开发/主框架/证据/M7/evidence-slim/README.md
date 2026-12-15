# 证据瘦身回执（2026-11-09）

范围：仅本地证据外置归档、产物忽略规则和历史报告链接解析。没有 SSH、ADB、网络访问、构建、部署、硬件操作或提交。

实际移走 11,420 个原始文件：11,405 个历史原始文本/源码上传/反编译等成员进入 7 个按里程碑的归档，另 15 个 ELF/APK/tar 产物直接外置。仅外置 15 个产物仍约 81 MiB，不能满足实际 `du` 分配占用小于 20 MiB，故本次包括历史细碎文本整合。所有外置对象在删除原路径前完成 SHA256 核对，最终又由独立读者逐成员核对。原始 JSON 内部引用保持不变，外置路径使用 [归档索引](../../ARCHIVE-INDEX.md) 解析，不在原文件名下伪造替代文本。

保留原位：全部 M0、当前 M7 文本、32 个 known-host 公钥固定文件、102 用户批准决策、074/075 严格失败完整记录和选定摘要/回执。M0 三份所有权清单及保留的非 M7 原始字节均 SHA256 不变。125 个敏感字段字面量候选未导出/删除，见 [TODO 清单](security-holds.json)，分类前不要自动暂存这些文件。

命令和原始结果：

- `python3 /tmp/km3-m7-evidence-slim-work/archive.py --execute`：首轮 rc=1；所有外置成员已核对后，原目录既有 0555 模式阻止删除。原始失败保留在 [archive-first-attempt.log](archive-first-attempt.log)。
- `python3 /tmp/km3-m7-evidence-slim-work/finish.py`：rc=0；重新读取核对所有外置对象，临时增加 owner 写权限完成删除，对仍存目录还原模式，见 [恢复回执](deletion-resume.json)。
- `python3 /tmp/km3-m7-evidence-slim-work/verify.py`：rc=0；11,405 个归档成员、15 个直接外置产物 SHA256 全匹配，11,420 个索引锚点唯一；保留文件及主机公钥固定文件原 SHA256 不变。见 [结构化核对](verification.json)、[完整输出](verify.log)。
- `bash tools/check-docs.sh`：rc=0；184 处 Markdown 引用、292 处仓库路径、166 个 CAN 写法扫描文件、25 个 tools 脚本索引、4 个 systemd 单元、90 项目录树检查。见 [原始输出](check-docs.log)。
- `git check-ignore --no-index --stdin`：rc=0；9 个 scoped 规则样本匹配。Git 不识别 ELF 魔数；本次另扫描魔数确认当前证据中无 ELF，并显式忽略 3 个已知无扩展名 ELF 路径；最终暂存检查仍由 Stage4 负责。

归档名、归档 SHA256、外部完整成员清单 SHA256 均见 [独立核对结果](verification.json)。tar 在导出前扫描全部普通成员的敏感文件名和真实私钥块；libgnutls 内嵌标记与当前系统公开包 ELF 完全同字节且 package MD5 匹配，原始依据见 [预检](tar-preflight.json)、[包查询](public-package-commands.json)。扫描不代表穷尽所有秘密；不确定候选保持原位。

历史报告只调整 Markdown 链接目标；没有重写测试、验收结论、限制或协议。见 [链接调整列表](report-link-changes.json)。历史不可变证据 Markdown/JSON 内部路径通过中央索引解析。

外部归档及 /tmp 下辅助校验脚本作为可复核/可恢复材料有意保留。无构建目录、硬件状态或其他人的改动被清理。


补充核对（2026-11-09）：根会话独立不透明文件扫描发现 9 个 Gradle `results.bin` 被首轮 result 文件名筛选误留，现以原 SHA256 单独外置。`python3 /tmp/km3-m7-evidence-slim-work/gradle_supplement.py` rc=0；复制后和删除前逐文件 SHA256 相等，原 7 份归档及其清单哈希不变。最新累计直接外置产物 **24** 个，历史归档成员仍为 **11,405**，累计外置文件与索引条目 **11,429**；首轮操作记录保留其当时数字。M0 NUL Git 状态回执、全部 125 个保留候选和主机公钥固定文件 SHA256 不变。见 [补充清单与原始结果](gradle-binaries.json)。
