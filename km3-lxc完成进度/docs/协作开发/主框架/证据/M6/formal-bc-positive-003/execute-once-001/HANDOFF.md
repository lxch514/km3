# 正式UI唯一发送：ACK可见，RESULT尚未在视口可见

command_id `01a1bb0d-9a9f-72a4-b72c-6ce15fe3bd93`；正式UI send tap恰好1次，type thruster.set_output，target_id字符串thruster.left，output_percent字符串1。durable issued marker已保留，绝不重发。shellrc1：TERMINAL_NOT_VISIBLE_PENDING_READONLY_NEVER_RETRY，不等于业务执行失败。

新UUID timeline1等待签名与派发，2–5已发出等待ACK，6 ACK已受理。20秒与final当前视口未见RESULT/execution_state/completion_basis；可能在下方，但尚无只读滚动证据，不能推断RESULT不存在。ACK真实设备来源与签名验收交root按ID关联server。

固定被动SUB前/后各3samples完整返回rc0，同RTboot7f964b4d-1a6e-4f2c-ba39-d0b1efefa4e6。before-last seq79131，after-first seq79179；submit0→1、dispatch0→1、stop_request0→2。单位为同RT纪元累计驱动提交/派发/停止请求数，boundary observed_wall_us为1794139590600728→1794139614616962，约24.016234秒；前/后各三样本rawNDJSON保留。两stop请求原因未在此推断。

pre→afterguard、pre→final所有已观测board字段diff均为空；CAN0/1四项TX仍全0。最后G30 exactidentity/pair/policy/PID守卫已完成。rawrc/argv/UTC/命令失败或timeout历史均保留见handoff-result.json及*.command.json。

程序已停，锁释放，无远端文件/持久进程需清理。未更改guard/source/config/trust/service/network/key；没有再按send、急停、A、API或commandIPC。下一步仅root独立server关联及必要另行门控的只读历史查看。
