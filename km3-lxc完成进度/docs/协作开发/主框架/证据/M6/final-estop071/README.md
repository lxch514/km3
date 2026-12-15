本目录仅保存071本地准备与验证。完整操作边界和入口见 tools/testing/final-estop071/README.md。当前无实际设备/网络调用、gate、consumed、issued、ALL-DEVICEOPS-STOP或实际验收结果。

真实root gate必须是本目录新的root-gate-*.json，精确字段：schema="km3-final-estop071-root-v1"、root_accepted=true、path="A"或"B"、issued_epoch、expires_epoch（正窗口≤360秒）、pins（runner.pins(plan)完整精确map）、known_hosts={path,sha256}（现有公共文件）、proof={path,sha256}。路径必须与--path相同。gate被SHA单独钉住且每调用重查字节、锁inode、hold、全局停止marker、源码、时间和全部proof引用。

proof精确字段：schema="km3-final-estop071-fresh-public-v1"、root_accepted=true、measured_epoch（0–360秒）、path、binding、runtime、settings、key_id、key_alias、policy、conditions、receipts、guards。

binding/runtime/settings/key_id/key_alias/policy必须逐字等于当前071 plan对应对象；是本次root新测并独立审查的摘要，不能复制fixture当实测。conditions必须与plan.paths[path].requires逐项一致、值均为bool true。receipts必须恰好包含所有conditions名称及fresh_board/fresh_vps/public_status/settings_all8/upgrade063，每个是{path,sha256}指向root accepted或root_accepted的公开JSON；upgrade063必须固定本次实际安装验收ef2ad2…引用。历史普通A0/B结束/物理操作收据只提供已完成事实；新测proof的measured_epoch不能借历史收据伪造。

guards精确为：{software_mock_instances:2,sync_enabled:false,can0_down:true,can1_down:true,can_tx_zero:true,raw_bcm_zero:true,hardware_fds_none:true,pending_commands:0,external_actors_closed:true,exclusive_adb:true,last_control_test:true}。root在GO前独立核对来源，真实runner仍重新采集固定前后board/VPS证据，不把proof替代实测。

local-tests001.stderr保存首次36例中的两个fixture共享引用缺陷失败；002/003/004保存收紧whitelist NOFOLLOW AST适配期间的本地缩进错误；005修复后36/36 exit0；006增加实际adapter的固定board/VPS源码选择fake subprocess校验后38/38 exit0。所有测试仅本机内存/临时文件，不运行旧runner/gate/probe的main，不调用设备或网络。后续最终验证以validation.json记录的最终文件SHA、完整原始输出和退出码为准。

修订009保存原source-freeze008.json/validation008.json。header-revision009.patch由原008三个文件精确重建并验证原SHA后生成；没有修改旧003/004。header-revision009.stdout/stderr记录51/51 exit0。当前source-freeze.json/validation.json更新为009完整最终字节与验证；实际设备验收仍未执行。

修订010：header-revision010.patch保存仅ui071.header_region候选筛选和4个测试的精确差异；修改前字节验证匹配source-freeze009。header-revision010.stdout/stderr为55/55 exit0，009冻结与验证保留。当前source-freeze/validation更新010；真实执行仍关闭。
