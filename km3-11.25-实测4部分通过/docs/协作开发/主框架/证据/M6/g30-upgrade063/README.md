# G30 upgrade063 本地最终准备

状态：`PINNED_AWAITING_ROOT_GO`。未进行ADB、SSH、网络或任何设备操作。已绑定主会话root UI来源审阅和056构建独立审阅；sourceformat最终delta仍待主会话审阅，新的GO尚未提供。初始关闭计划原样保存在`plan-initial-CLOSED.json`，SHA7cfbfc7055d2a687e65313282e31105474e982ff4b7e8c0f0fbcd14808bf4ac0；初始runner保存在工具目录`upgrade-initial-prep.py`，仅作差异证据，不执行。

本地入口：

```
python3 tools/testing/g30-upgrade063/upgrade.py
python3 tools/testing/g30-upgrade063/upgrade.py --check-complete
python3 -m unittest discover -s tools/testing/g30-upgrade063 -p test_upgrade.py -v
```

`--check-complete`现在退出0，校验旧来源、新APK唯一同签名和81源码输入；这只是本地完整性检查，输出仍为`CLOSED_UNTIL_REVIEW_AND_FRESH_GO`。没有将关闭的审阅占位符伪造为accepted=true。

最终056本地交付固定值见只读`delivery-v3-pins.json`：main APK SHA1147abb7c82f06daeca77b6fd1a325599e24e3b18c9c80794a31a29d58280d61，22673567字节，已复制到本目录artifacts/且本地apksigner验证唯一signer9e76304b1179aefc9f81ad46dc8e4be1e7d05bab93c01b4312f5597f8605612b。原manifest副本SHA80a67e1245aa5ef1fa62c0379bb6d0fb2f25252ad18f770c08f3dd6149d675e5，semantic SHAec3ae1afa2b8bf5941c8349ad4850c265f039efee1d5a5c8c78dd1808f95bc12。

manifest实际结构是semantic.inputs，schema为km3_explicit_source_inputs_v1；canonical定义为SHA256(UTF8(json.dumps(semantic, ensure_ascii=False, sort_keys=True, separators=(',',':'))))。semantic包括实际source_root=/home/zakiu/km3，时间戳不参与。新清单路径集合必须严格为旧78+StatusTrace.kt、StatusTraceTest.kt、DirectFrameSequenceTest.kt；kind=file精确检查sha256/bytes，唯一proto symlink精确检查target及target文本hash/bytes。

`frozen-source81/`按manifest显式清单逐项复制了80个普通文件和1个文本符号链接，未对未知目录广泛复制。proto链接保留../../../../device/proto。manifest的source_root仍是056实际构建根/home/zakiu/km3；校验器以显式override核对冻结副本和当前根相同81项。没有在冻结目录构建，也不声明可复现构建。只遍历三个明确source_roots检查未评审新增源文件；在stat和下降前跳过名为harness的目录项，未知符号链接不resolve、不跟随。旧78仅绑定旧manifest/APK/005receipt，不与新版workspace比较。

执行前主会话必须创建真实ui_source_acceptance（accepted=true、helper_sha256、新manifest sha、scope=pure-ui-helper-diff-and-new-source-semantics），更新plan接受文件路径/hash并把status改为PINNED_AWAITING_ROOT_GO。当前plan已绑定root-ui-source-acceptance001.json的真实审阅，初始ui-source-acceptance-CLOSED.json仍保留accepted=false作历史证据。随后另需<=360秒的root GO精确绑定runner/helper/plan/source/APK/cert、root_review以及fresh_prerequisite_proof。后者为主会话刚采集的JSON证据，scope=g30-upgrade063-prerequisites、issued_epoch<=gate issued_epoch且年龄<=360秒，board_ready/vps_ready/no_pending_commands均为true。历史059不满足这项新鲜前提。

唯一未来执行形状为`python3 tools/testing/g30-upgrade063/upgrade.py --execute --gate <主会话GO文件>`。共用g30-remote-login/phase.lock与hold.json；排它锁+hold检查+首次设备操作前创建不可重复upgrade.used。允许一次主APK install -r、一次正式MainActivity启动并绑定新PID；无自动回滚或设备清理。安装失败保留调用rc和阶段，禁止第二次安装/启动。所有raw UI/dumpsys只驻内存，不截图、不保存或hash原始XML。所有包password/login检查优先于前台查询和值提取；foreign/unreviewed UI或不确定调用锁止ALL后续设备操作。

接受test APK路径/hash、UID10140、policy stat/hash、公钥full fingerprint、登录及all8设置保留。设置058已保存，永不再保存。被允许的坐标只能由严格UI校验生成并一次消费；只允许状态、设置及必要时一次精确在线device卡。frame/header/nav/body守卫仍是005原范围；A/B均接受且记录实际channel，freshB不能宣称A通过。seq3/1Hz留064/065，无额外状态滚动；禁止控制、ESTOP、trace activation、instrumentation、网络设置或硬件操作。

旧005冻结main SHA2d3560d2bf731a68e374672aa0eaa0199b8e1e76df823860aea0a461c5142bc0、test SHA844c38e047f468a8e84e0f7cd4ef91089e32283d7a98e9f962e563a13db252e4，两个APK本地唯一同签名已验证。原005文件未修改。

验证：offline-finalization-tests.log记录26项测试退出0，包括真实81格式、canonical漂移、输入集合/数量漂移、proto文本链接、未知链接不跟随、harness项下降前剪枝、新鲜GO形状、历史前提拒绝和GO制品漂移。初始14项结果保存在offline-tests.log；首次13/14夹具失败因误取已mock的guard，改为预先保存原函数后修复，其说明在initial-offline-failure-note.txt；无设备失败或重试。后续最终固定值/命令退出码见finalization-receipt.json及finalization-pins.json。
