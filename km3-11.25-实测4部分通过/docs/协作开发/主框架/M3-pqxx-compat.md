# M3 libpqxx 6.4.5 断连异常资源修复

真实 PostgreSQL16 ASan 检查发现：本机 libpqxx 6.4.5 在已终止的本进程数据库连接上开始事务时，`connection_base::make_result` 先计算编码，`encoding_id()` 抛出 `broken_connection`，此时 `PQexec` 返回的 PGresult 尚未进入结果对象 RAII，产生2264字节泄漏。Store 捕获异常时已经无法取得该私有指针。

只修同版源码的所有权交接：用 `unique_ptr<PGresult, PQclear>` 保护编码计算阶段，编码成功后释放给原有 result 构造函数。异常类型、断连守卫、事务语义不变；不关闭 LSan，不改系统库。

来源固定为官方 [libpqxx 6.4.5 tag](https://github.com/jtv/libpqxx/tree/6.4.5)，commit `a6b1d60e74c1427c8ac2324b85cd4a0dc2068332`；归档 SHA256 `077955ae3187a76ce8fc2166f07477eeca53a464363e6cedb686c22a6a556477`。构建脚本还核验原始 connection_base.cxx SHA、补丁零fuzz试应用，再按 none/address/thread 构建静态库。原始 tag API、各构建完整命令/rc、编译器/flags/源与库hash见 [证据目录](证据/M3/pqxx-compat)。

入口为 [tools/build_pqxx_compat.sh](../../../tools/build_pqxx_compat.sh)，默认只读 dry-run；`--build --prefix` 仅允许全新的、当前用户所有目录下的非系统路径，不运行 sudo/APT，不替换共享库。构建样例：

```bash
mkdir -p /tmp/km3-pqxx-local
bash tools/build_pqxx_compat.sh --build --sanitizer none --prefix /tmp/km3-pqxx-local/none
cmake -S server -B /tmp/km3-server-local -DKM3_SANITIZER=none -DKM3_PQXX_PREFIX=/tmp/km3-pqxx-local/none
```

本次产物（这些是隔离验证路径，不是系统安装）：

| 模式 | prefix | 静态依赖插桩 |
| --- | --- | --- |
| none | `/tmp/km3-m3-pqxx-native/prefix` | 无 sanitizer |
| address | `/tmp/km3-m3-pqxx-asan/prefix` | ASan + UBSan |
| thread | `/tmp/km3-m3-pqxx-tsan/prefix` | TSan |

server CMake 强制校验 prefix manifest 的版本、补丁标识、sanitizer 和静态库 SHA，不默默回退系统 libpqxx。最终 server及M5发布都使用修补静态库，运行仍动态链接原生 libpq16。Release明确 `KM3_SANITIZER=none`，不把测试-only修补环境当作生产已部署。

主会话独立执行 [最小回归程序](../../../tools/testing/verify_pqxx_disconnect.cpp)，只使用本机专库及该程序创建的两个连接，仅终止自己的 victim backend，不建表/schema：

| 对照 | 退出码 | 原始结果 |
| --- | --- | --- |
| 系统6.4.5 + ASan | 1（预期重现失败） | LSan2264字节/2 allocations |
| 修补静态库 none | 0 | broken_connection仍抛出，新连接SELECT42恢复 |
| 修补静态库 ASan/UBSan | 0 | 同一行为，无LSan/UBSan告警 |
| 修补静态库 TSan | 0 | `setarch x86_64 -R`，无race告警 |

准确 argv/环境覆盖、二进制hash、完整stdout/stderr与ldd见 [独立复验summary](证据/M3/independent/pqxx-compat/summary.json)。三个修补产物均不加载系统libpqxx共享库；TSan只加载libtsan.so.2、不混用0。语法/帮助/默认dry-run另有rc0记录。存储完整真库矩阵及服务进程矩阵另见对应M3报告，不能用最小复现代替整套验收。

测试环境补充：本机GCC11 TSan缺少pthread_cond_clockwait截获，纯condition_variable最小程序出现double-lock报告；已使用现有GCC12 runtime显式链接并核验ldd，没有安装系统包或设置suppression。无DB纯竞争positive control在同runtime下仍报告data race/rc66，见M3/storage的tsan12-positive记录。该环境差异及原失败均保留，不将无告警推断为所有并发路径安全。

工具异常也保留：依赖修补子任务两次在回合末收到运行工具“possible cybersecurity risk”标记而异常结束；此前生成的源、库、manifest与日志仍在。恢复任务缩小为普通构建/来源文档，不再执行DB动作；后置测试由主会话及已授权存储任务独立执行。未申请额外权限、未修改安全检查或系统库。此异常不是代码验证结论；本报告依据实际产物和独立复验。
