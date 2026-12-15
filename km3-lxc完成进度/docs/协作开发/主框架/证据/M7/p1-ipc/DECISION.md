# P1-5 IPC 权限隔离决定（2026-11-09）

**本轮待办，不执行部分迁移或现场操作。** 用户要求此项必须具备安全且经过验证的回滚；当前既有部署回滚不能覆盖完整迁移所需的特权对象，覆盖后的回滚路径也尚未实现或验证。此决定基于只读源码分析，不是 mock 或现场回滚通过的证据。

现状及耦合边界：

- `device/src/middleware/ipc.cpp:46` 对 RT command socket 按有效 UID 过滤，并先 bind 后 chmod；`device/src/core/runtime.cpp:450` 的 video PULL 也先 bind 后 chmod。
- `device/src/video/catalog.cpp:27` 执行日志轮转；当前部署工具 `tools/deploy_board_remote.py:658` 附近的 unit 共用 km3 身份和私有 0700 日志目录。
- 现有回滚 `tools/deploy_board_remote.py:799` 附近恢复 current、unit 和日志元数据，不覆盖新建用户、组、成员关系、配置 ACL 或新共享目录。
- core 持久化工作线程在构造完成前启动，RT pipeline 在 boundary 线程内初始化（`device/src/apps/rt-controller/main.cpp:137`、`:412`）。在 bind 附近临时更改进程全局 umask 会与其他线程的文件创建竞争。

完整方案需同时设计：配置对新身份的受控读取（例如 root:km3 0640 及隔离 ACL/组）、video 独占 0700 日志目录和父目录遍历权限、RT command/state 的私有 0700 目录和 UID 过滤、video 单独的组共享绑定目录，以及所有线程启动前设置的全局 umask。回滚必须覆盖账号、组及成员、权限/ACL、目录、配置与服务，并验证完整迁移及恢复后的访问和服务状态。

未来可在回滚完整实现后，使用完整覆盖的隔离替身验证确切 guard 执行路径，再按授权计划实施；用户并未明确要求部署前必须对真实服务强制注入故障。本轮不做账号、ACL、video、日志或 umask 的部分修改，不进行现场探测。P1 其他项目各自继续。
