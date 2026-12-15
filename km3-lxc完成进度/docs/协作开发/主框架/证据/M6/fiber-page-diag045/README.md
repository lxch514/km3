# 045 独立只读页面诊断

默认入口：`python3 -B tools/testing/fiber-page-diag045/diagnose.py`，只读本地plan并输出，不接触设备。实际入口只有新的 `--execute-gate <root gate>`，需要root独立审查后GO；用户后续授权已由root传达，本次仍未GO实际。030源码、冻结、失败回执和used marker均未改。本目录不含任何input、nav、BACK、start、Save、seek、scroll、control、签名、密钥或恢复方法。

实际最多3条ADB、最多30秒，固定顺序XML→activity metadata→input_method metadata。首XML只在内存，先检查所有package的密码（包括空），再检查package，只允许KM3和已知pinyin。任何密码、其他foreign或无法证明公开设置页源关联，立即结束，后两条不执行。即使rc非0也先对可解析XML做密码检查。XML尺寸/格式未知同样停止。前三条精确argv和UTC/rc可以保存；stdout/stderr、XML/dumpsys、unknown值及其hash均不保存。

公开设置页证明要求唯一所选device/name、至少两项无歧义tag/至多3层祖先label关联字段，并属于同一个唯一可滚动ScrollView。证明前不导出字段值或几何；证明后host值只允许空或192.168.144.10，port值只允许空或8888，其余六项只允许原值。未知字段值只输出UNEXPECTED_PUBLIC_VALUE。输出公开关联bounds/focus、nav/body/app-root bounds，以及冻结005纯HEADER/NORMAL_FRAME/SETTINGS_VIEWPORT/VISIBLE_FIELDS守卫MATCH/MISMATCH，异常原文不落盘。允许knownIME resize被观察不代表允许任何030动作。

正常页守卫只是纯函数诊断，所有真实命令闭集仅3个固定reads；没有借045进入设置操作的入口。第二条只保留Main foreground布尔值，若不匹配则不读取第三条。第三条只提取已知IME四项metadata，未知值固定UNKNOWN。root gate需准确字段：schema=km3-page-diag045-root-v1、root_confirmed/user_readonly_confirmed=true、issued_epoch（≤360秒）、source_sha256（冻结005）、plan_sha256、helper_sha256、tests_sha256。每条命令前重查gate/源码hash与hold；新scope锁和diag045.used保证一次执行。真实回执只写本目录receipt.json。

9项离线测试覆盖：任何package空密码优先、foreign阻断、已知IME resize公开bounds可见但旧动作守卫不通过、host/port白名单、unexpectedvalue不保存/hash、tag/label冲突、未知容器、metadata未知值脱敏，以及fake transport首密码XML后其余两call不会发生。测试临时gate/marker/receipt全部位于本目录临时子目录并已自动清理；没有root实际gate、实际marker或设备临时文件。原始命令/退出码和日志见checks.json、tests.stderr，文件hash见freeze.json。

root review小修正：所有package密码检查仍在最前；唯一source ScrollView边界测得后，在候选关联或读值之前，跳过zero-area或完全不相交EditText，仅输出offscreen_ignored_count。可见未知关联仍停止。新增1个fixture同时验证zero-area/offscreen匿名值不泄漏、可见host/port仍可诊断、offscreen password=true仍先阻断。现10项tests rc0，默认rc0；新日志offscreen-fix-tests.stderr/offscreen-fix-checks.json，旧9项日志保留，无actual调用。
