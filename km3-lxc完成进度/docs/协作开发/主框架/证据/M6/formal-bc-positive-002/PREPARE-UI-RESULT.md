# UI准备：停止于新鲜度守卫，发送0次

preflight/status/settings各执行一次，rc0；control-fill唯一一次rc1，原因FRESH_HEADER。未重试，未额外view/scroll；设置阶段按计划内部滚动3次。没有输入1、没有send tap、issued marker不存在，也没有filled-control-plan。当前停在控制页，output_percent字段为空。

实际App状态页路径B/新鲜，RT boot为7f964b4d-1a6e-4f2c-ba39-d0b1efefa4e6，三次source seq为72472/72478/72486，UTC为11:10:53.776366/11:10:57.335070/11:11:00.879421。仅证明source前进，不拿UI刷新代替1Hz源证明。

设置页确认原key_id、自检true、direct host/port空，不保存设置或操作密钥。控制页可见精确设备ID、路径B、thruster.left、thruster · mock · 可用、thruster.set_output、0–80.000000%范围，field为空。新鲜header未满足0–2秒条件；其原文被既有白名单省略，不能猜测具体原因或擅自放宽条件。

精确板端只读初snapshot证实config/trust SHA、两mock、software总线、SYNC false、core5803/RT1207/video2221/CAN0，CAN0/1 TX全0。守卫失败后立即停止，无后续ADB/SSH或post snapshot，故前后差异unknown。此阶段未授权IPC采样，未执行。

所有action/命令rc、UTC、argv与公开输出及节点已保留。2–3项非白名单文字按审阅规则省略，因而未存截图；未改源码/白名单/守卫，不保留rawXML或系统dump。runner/plan/board保持gate精确SHA。phase.lock已释放，无远端文件/持久进程或清理事项。

详细字段与证据索引见prepare-ui-stage-result.json。execute-once仍关闭，下一步由root独立核验，不自动重试。
