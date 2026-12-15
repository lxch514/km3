# Incoming预置：精确本地计划，005历史绑定等待006

本轮没有SSH、ADB、上传、远端mkdir、ldd、RT validate、启停服务或配置/current修改。005和f121保留历史；header年龄修复触发006来源更新前，runner和receiver的`HISTORICAL005_PENDING006_UPLOAD_CLOSED`绑定在代码中直接拒绝真实执行，不能用旧批准或忽略source漂移放行。

## 待审对象

| 文件 | SHA-256 |
| --- | --- |
| [incoming_remote.py](incoming_remote.py)：固定四文件receiver | `1be5a914a0dc5bbd69405fbb91f72de479cacd888795372366cee72d0e54af40` |
| [incoming_upload.py](incoming_upload.py)：本地计划/显式上传runner | `664d116fdae6c0ae5e50438e0a2c2812309db209a9a60a6728d3d56bc3538dd2` |
| [test_incoming.py](test_incoming.py)：实际receiver隔离验证 | `628f12517da382373f80f948a460dfee5225a35179d85c90d85cc1403d56c631` |
| [incoming-upload.packet.json](incoming-upload.packet.json)：精确stdin，1412096bytes | `30b7410984663bbc13e4d3122ce9dddb5334a32523edeb172a1ef3e8eaf842fb` |
| [incoming-upload.plan.json](incoming-upload.plan.json)：完整SSH argv模板/源码字符串与stdin引用 | `996bbfc75028f6e738bbcc98e7113b5a56d3d645d6df4e659abc747f66b21010` |

默认`python3 -B incoming_upload.py`只输出本地计划，不写文件/不连接。`--write-local-packet`已显式执行一次，仅生成本目录精确stdin文件。`python3 -B incoming_remote.py`默认也只打印关闭状态，无现场读取/写入。

## 005历史packet的恰四项

| 文件名 | bytes | SHA-256 |
| --- | --- | --- |
| `km3-rt-controller` | 963728 | `3d2d5d3767b2bafeac540ecbda2d2a593f504e00b7f3b76603c4402a32c465cf` |
| `board_backend.py` | 24787 | `cc77c62bd69557eea0944ccfdc0280de400903df5df4658ad30347c78ee79629` |
| `prepare.py` | 32635 | `8e33f772e9dfa885ea1d8717e71e316f553fe99d5b7b3e225590b867a468cb99` |
| `board-plan.approved-baseline005.json` | 37484 | `f121738875f76adeaad3860d1d00ac63c245398bc610909e762bfdfc022672be` |

预置目标（当前未创建）为`/opt/km3/.c6-runtime001-input-005`，root:root0700，四个文件各root:root0600。没有gate文件、模板config、unit、密钥或其他额外payload。原backend、prepare和005冻结未改；新final plan f121未改/覆盖。006到来后只更新精确payload/source/target/plan绑定并生成新的packet与审核SHA，不覆盖这里的历史证据。

## 审核SSH argv与stdin

[计划JSON](incoming-upload.plan.json)包含逐元素`ssh_argv_template`，远端命令由`shlex.join`构造：`ssh -o BatchMode=yes -o StrictHostKeyChecking=yes -o ConnectTimeout=8 root@192.168.0.246 <python3 -B -c FIXED_SOURCE ...>`。fixed source全文已在argv中shell安全引用，另有sourceSHA；stdin恰为上述packet字节，SHA和长度固定。模板只有独立upload gate的base64和SHA占位符，尚无任何gate。实际上传若将来另获批准，runner先在本地核对自身/source/packet/gate的精确SHA和有效UTC窗口，随后记录完整实际argv、stdin引用/长度/SHA、UTC、原始rc/stdout/stderr；不能用本地计划本身授权远端动作。

[gate模板](incoming-upload-gate.template.json)的批准字段仍全部null/false。其phase仅`UPLOAD_ONLY_NO_RT_EXECUTION`，与activate/restore的独立10分钟gate无关。当前代码还有005历史绑定硬关闭，因此即便填旧gate也不会连接或写入。根会话后续批准006时需给新的精确绑定与gate，不能直接执行这份005候选。

## 预写guard与允许动作

receiver先验证stdin固定SHA和恰四个payload的解码hash/size，再只读核对：serial/OSboot、原config完整SHA+metadata、current原始链接+metadata、新trust与8个unit/dropin文件、原RT及非RT PID/starttime/ELF、实际RT argv/依赖传播和Restart/User/Group、CAN TX全为0；并对关键file metadata/hash在服务查询后再次核对。只使用`systemctl show`四个固定unit。既有`.deploy-lock`须仍为批准inode/owner/mode并非阻塞独占取得，共同写者冻结前提由独立upload gate明确批准。

目标目录必须不存在（含broken symlink）；最终原子mkdir遇存在即失败，不覆写也不重试。仅创建该root私有目录，用已打开目录fd+O_EXCL/O_NOFOLLOW逐个创建四个固定flat文件，写后fsync、核对hash/size/uid/gid/0600，fsync目录及父目录，末尾重复runtime/config/current/trust/PID/CAN guard。脚本没有业务激活能力，不运行上传的脚本或ELF，不调用ldd/validator，不start/stop/reload/enable任何服务，不改config/current/trust/unit。

失败保留partial目录与文件（包括最后尝试但未确认的文件）；stdout记录已确认项目/最后尝试文件/error，SSH runner保存原始输出。无扩展清理、自动重传、已有目录接管或覆盖。任何后续清理必须main另审明确路径与身份。

## 仅新增路径的本地验证

[incoming-receiver-tests-001](incoming-receiver-tests-001.stderr)：9/9，rc=0；没有重跑既有40测试。使用实际receiver/guard/file-fd实现、隔离临时文件系统及只读fake unit reader：四文件内容和0700/0600所有权、runtime/config/current/trust保持、已有目录拒绝、config漂移前拒绝、实际写后fsync故障保留partial且拒绝重试、postguard外部trust改动保留、非法packet拒绝、持续BrokenPipe、默认不连接与缺批准提前拒绝。原始注入/状态在stdout；全部临时fixture已清理。

本地packet生成与remote默认dryrun均rc=0，argv/UTC/rc/raw输出分别保存在`incoming-local-packet-001.*`及`incoming-remote-default-001.*`。无实机上传或硬件验收声明。
