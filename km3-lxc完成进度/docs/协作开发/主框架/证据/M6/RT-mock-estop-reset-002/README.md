# RT 软件 ESTOP 锁存复位 002：SQL 修正，本地默认关闭

001 的实际执行在 VPS 只读预检失败后停止：`STOPPED_NO_MUTATION`，SSH2、restart0、`restart_possibly_issued=false`，没有 restart-issued marker，mode仍未测量。001 的全部文件和 consumed 保持原样。

001 用全局 `SQL.replace("'pending',", ...)` 添加 total 投影，误改了 `IN ('queued','pending','sent','acked')`。002 只把这一句改为完整固定 SQL，明确保留四个 pending 状态。runner 和原13项测试逐字节不变；unit、ELF、config/trust、双软件 mock、SYNC、FD、CAN、PID/epoch、mode、锁、hold、360秒 root gate、30秒前检、单次重启、无自动恢复及 SSH预算，均沿用原实现。运行时原始可信来源仍指向 B4-live-prep-011 和 restored008，不给旧证据换名。

默认入口：

```sh
python3 -B docs/协作开发/主框架/证据/M6/RT-mock-estop-reset-002/runner.py
```

外部调用0。独立 root 审阅最终来源后，需在002目录自行创建新的严格 gate并绑定已有 M6 known_hosts；没有创建授权文件。实际 CLI：

```sh
python3 -B docs/协作开发/主框架/证据/M6/RT-mock-estop-reset-002/runner.py \
  --execute --gate /home/zakiu/km3/docs/协作开发/主框架/证据/M6/RT-mock-estop-reset-002/ROOT_GATE.json \
  --gate-sha256 ROOT_REVIEWED_RAW_SHA256 \
  --known-hosts /home/zakiu/km3/docs/协作开发/主框架/证据/M6/B4-live-prep-012/root-known-hosts-001 \
  --attempt ROOT_NEW_ATTEMPT
```

gate精确七字段：`schema`=`km3-rt-mock-estop-reset-root-gate-v1`、`approved`=`true`、`source_sha256`=本次默认输出的完整 sources map、`inputs_sha256`=仅 `known_hosts` 原始SHA、`not_before_utc`、`expires_utc`（带时区，最多360秒）、`constraints`=默认输出的完整 constraints map（类型和值均一致）。002 source/inputs和marker均独立；禁止重用001 gate、删除001 consumed 或把失败当成已完成重启。

所有原检查与备份/回滚限制见 [001说明](../RT-mock-estop-reset-001/README.md)。唯一允许的生命周期调用仍是同一 unit、同一ELF的一次 RT restart。前测mode必须estop，后测必须mock或stopped；重启失败、SSH不确定或postcondition失败后，保留状态和日志，不自动重试或恢复。累计 overflow 未测量，不能声称0。物理执行器帧额度0，A光纤延期。

本地完整验证入口：

```sh
python3 -B docs/协作开发/主框架/证据/M6/RT-mock-estop-reset-002/test_sql_pg16.py
```

保留原13项假测试，新增6项真实PG16测试，共19项。测试只启动当前普通用户拥有的 `/tmp/rt-reset002-pg16-*` 私有0700集群、私有Unix socket，`listen_addresses=''`、socket权限0700；不连接现有数据库、不监听TCP、不用sudo。只有 `devices` 公共最小列和 `device_commands(id,status)` 两表。测试直接从实际远程脚本定义渲染SQL，执行旧001实际失败脚本中的原SQL，以及新002实际渲染SQL：旧查询真实rc1，新查询rc0且total2/pending0/modeestop；queued/pending/sent/acked逐个返回pending1，真实PG生成的mode、epoch、freshness结果经过原验证器。fixture写入只发生在此自有临时数据库。

`local-pg16-001/commands.json` 保存全部41条真实 argv/rc，配套原始stdout/stderr、旧/新实际SQL和渲染脚本；server isolation结果证实PG16且空监听地址。最后pg_ctl stop rc0，自有cluster/socket已清理；仅证据文件保留。独立复跑会写新编号的本地证据目录，不覆盖首轮证据。

最终验证追加：测试工具补充“start一经尝试，失败也先确认stop”的清理保护后，重新运行19项，rc0，2.789秒。原首轮证据未覆盖；新原始PG证据为local-pg16-002（另41条），停止rc0且removed=true；完整测试stdout/stderr保存在tests-final.stdout/stderr。若stop返回非零，cleanup记录removed=false，保留自有目录并失败，不作进一步清理。生产runner与addon无变化。

stop超时/异常也保存rc=null的命令记录及cleanup.stop_error，cluster_removed=false/removed=false，并保留自有cluster。该异常路径已用纯假stop测试确认；最后真实19项再次rc0，原始日志tests-final2.stdout/stderr及local-pg16-003，cluster_removed=true。先前两轮证据均保留。
