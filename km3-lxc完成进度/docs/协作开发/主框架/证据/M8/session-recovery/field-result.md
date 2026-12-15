# M8 §五：有效会话自动恢复实测失败

结论：已完成且仅完成一次真实 km3-server stop + 正式 App cold-start 场景。停服期间路径 A 新鲜、急停按钮 enabled；服务器恢复、设备经路径 C 重新上线后，App 在 60 秒观察窗内仍 session OFFLINE/offline_notice=true，不能认定自动恢复通过。没有用户再次登录、任何 UI 控制点击或急停触发。

执行命令（主会话明确 GO，用户已登录，网络写冻结）：

```text
python3 -B /home/zakiu/km3-artifacts/M8/session-recovery/session_recovery.py --user-logged-in-root-go
rc=1
result=STOPPED code=APP_AUTORESTORE_TIMEOUT_NO_RELOGIN
```

冻结执行器 SHA256 `3ed16b92550885820c615f504a0e6eef4d3a00f9b78ded05217ab7e82660b533`，公开策略 `b73cc4f6ab8bdf57f85b6be34a8da6b655f0007ad8717ea2b75ee075b9740652`。

原始证据：`km3-m8-session-rawretry-20261110T015819.jsonl`；独立新 SSH 恢复复核 `20261110T020027Z-actualcycle-independent-recovery.jsonl`。此前首次尝试只创建 timer，因 human duration parser 故障在 stop 前中止；保留其失败日志/marker，并已经明确授权精确清理 timer。首次 stop=0/Apprestart=0，不能与本次真实场景混淆。

## 前置与停机

- 本次会话预检时刻 server_epoch=1794275902.910111（2026-11-10T01:58:22.910111Z）。total2/valid1、剩余84987.962889秒；有效票据创建2026-11-10T09:34:50.87332+08、到期2026-11-11T09:34:50.873+08，未撤销。所有读取仅选聚合元数据，无会话ID或凭据。
- 公开 App/status_page/A/FRESH age0/sessionPRESENT/offline_notice=false/estop_enabled=true；固定 device_id 校验通过。readyz200、device online age0.210690秒。
- 五站点 dev/staging/prod/km3=200、admin=302；TLS1.3、禁代理、不跟随重定向。
- systemd-run 创建 `km3-m8-session-rawretry-20261110T015819.timer` rc0。active/waiting；DBus raw NextElapse t18466400854911，TimersMonotonic a(stt)1 OnActiveUSec300000000/deadline一致；剩余297.351706162秒，非 human duration。
- `systemctl stop km3-server.service` rc0，is-active rc3/inactive；再次校验 timer active/waiting、剩余293.734829078秒。实际 stop 命令计数1。
- force_stop_main/launch_main 均 rc0，唯一一次 App cold-start；随后 PUBLIC_APP/status_page/A/FRESH age0/sessionOFFLINE/offline_notice=true/estop_enabled=true。只观察按钮，无 tap。

## 恢复及失败

- 显式 start 前服务端 date=1794275920（2026-11-10T01:58:40Z），`systemctl start km3-server.service` rc0；readyz 首次503，重试后200。device 新last_seen=1794275924.208 > start epoch，age0.546927秒，online。
- 此后 60 秒有界观察中所有公开 UI 结果仍 sessionOFFLINE/offline_notice=true，均 A/FRESH age0、estop_enabled=true。超时按原守卫返回失败，没有点击/导航/重新登录/再次重启 App。
- finally 显式 start rc0，readyz200，device online age0.716883秒；保留自动启动 timer。失败后没有继续 ADB。
- 02:00:27Z 独立新 SSH：km3-server active/running、MainPID1546460、启动时刻01:58:40Z、Resultsuccess；timer active/waiting，自动启动service inactive/dead尚未触发。readyz200，device last_seen02:00:27.859Z、age0.519122秒。
- 聚合会话数量/创建/到期/撤销元数据前后完全相同（total2、valid1、剩余84862.131134秒）。自测试前置时间起 julie成功login=0、全用户login_failed=0；五站点状态码全部不变。故此次不能归因为此前 M7 的“唯一票据早已过期”前置缺陷。

限制：只证明当前冻结正式 APK 在一次已授权场景中，服务恢复后60秒内未自动恢复会话；没有读取 App 私有存储/凭据、日志或网络请求，尚不能仅凭现场证据确定内部失败原因。没有额外真实 stop 预算/自动重试。

清理：原始及 rawretry 消费标记均保留，外部冻结执行器/测试/说明保留用于复核。此记录时 rawretry timer 尚保留，待主会话在独立健康确认后明确授权精确取消；尚未误写已取消。没有源代码/index/commit/板子/网络变更。

## 最终清理与交接（已完成）

主会话随后明确授权只清理 exact rawretry timer。新 SSH 在02:05:00Z检查时，它已于02:03:25Z触发并被 systemd 回收；精确 oneshot journal rc0：`Started /usr/bin/systemctl start km3-server.service.`，随后 `Deactivated successfully.`。原服务器仍 MainPID1546460、启动01:58:40Z，说明该自动 start 没有重启正在运行的服务。

一次冗余 `systemctl stop <exact timer>` 返回 rc5/unit not loaded，保留该原始失败，不冒称stop rc0。继续只读核对：is-active rc3/inactive；精确 list-timers rc0/空，queued_timer_count=0；readyz200，device online heartbeat age0.119374秒。全部清理证据位于 `*-actualcycle-final-timer-cleanup.jsonl`（含冗余stop失败）和 `*-actualcycle-timer-already-fired-proof.jsonl`（已触发成功、同PID、零队列证明）。

最终交接：默认 P0 正式 APK 对有效既有票据的本场景自动恢复失败，已独立排除“预先票据过期/新登录/服务器未恢复/设备未重连”这些前置因素。真实 stop1/Appcoldstart1/ESTOPtap0；服务器恢复健康，自动timer队列0；两份消费标记和全部失败日志保留。没有读取私有prefs/token/logcat，没有源代码/index/commit/板子/网络改动；本 worker 不再执行远程动作，后续源码修复由主会话分配。网络写冻结可由主会话解除。
