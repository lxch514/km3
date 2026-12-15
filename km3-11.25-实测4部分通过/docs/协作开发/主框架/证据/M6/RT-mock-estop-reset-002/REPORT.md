# 002 本地修正交付记录

唯一生产路径变更：remote_steps.py中错误的全局字符串替换改为完整、显式固定SQL，pending过滤精确四项。runner.py与test_runner.py保持001逐字节一致。新增test_sql_pg16.py只用于本地独立PG16验证，不进入远程执行源。

001实际失败：21:51:04–21:51:09，板只读SSH rc0、VPS只读SSH rc1；总SSH2、restart0，没有issued。旧实际渲染脚本SHA85fd1a579a7085822f918f58432c3c556d00ca62dd4b9500b3c6ce6cc9e9a6e0，内含被误改的IN列表。旧actual stdout只有固定readonly selection失败和空partial；未记录数据库内部错误。本次本地真实PG明确复现为 `operator does not exist: text = bigint`，不是把本地错误冒充VPS原stderr。

首轮完整验证：`python3 -B docs/协作开发/主框架/证据/M6/RT-mock-estop-reset-002/test_sql_pg16.py` rc0，19 tests，3.547秒；原13项假测试全部保留，6项新增真实PG测试通过。PG原始41条命令、rc、输出保留在local-pg16-001。旧SQL rc1为预期回归结果，新SQL及所有fixture操作rc0，最后停止rc0。cluster/socket已删除，没有触碰现有PG、SSH、ADB、远程SQL或生命周期。

原001 metadata遍历事件和首轮静态测试误匹配留在原REPORT，未改写。root自身review list/dict setup错误另存其独立证据，不是002实现原因或修复内容。此轮额外一次查看本地输出时误写008-new-exact-actual-query.stdout，文件不存在；正确为009。该本地文件名错误无实现影响。

边界：仅写002及自有/tmp；没有rootgate、known_hosts、consumed、issued或actual attempt。新stage不会解锁001旧额度。总overflow计数仍未测量；mode与硬件状态仍需后续fresh rootgate实际预检。临时PG已停止清理；source-freeze和lineage保留精确来源，不重标历史验收。

路由复用：parent last_token_usage.input_tokens unknown；parent保守估计95000，仅估计不是实际usage。任务继续限定SQL修正和本地验证，没有递归委派。resolved model/effort元数据仍不可核验。

最终测试工具清理修正：将started-attempt标志移至pg_ctl start调用前，避免启动返回不确定时未经确认停止就清理目录。stop非零或不确定则不会删除cluster。此修正不改变runner/addon。重新运行相同19项，rc0/2.789秒；local-pg16-002另41条原始命令保留，stop0/removed=true。首轮全部记录保持原样。

按root补充要求，stop不确定异常路径也显式记录cluster_removed=false并保留目录；假stop TimeoutExpired检查见cleanup-uncertainty-check.json。最终真实19项第三轮rc0，日志tests-final2.stdout/stderr和local-pg16-003，stop0/cluster_removed=true；所有旧日志均未覆盖，生产source无进一步修改。
