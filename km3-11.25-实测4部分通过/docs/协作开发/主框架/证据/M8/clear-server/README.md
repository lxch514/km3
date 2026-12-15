# M8 服务端解除急停锁存拒绝证据

服务端 REST 与前端 WebSocket 在共享命令准入点验证包络、设备和权限后，以 HTTP 422 / `ECOMMAND_REJECTED` 拒绝 `estop.clear`，提示仅允许路径 A 直连设备。在线和离线测试各使用新生成、验签成功的 P-256 命令；检查命令表与尝试表数量不变、命令不存在、待发队列为空、设备未收到命令。服务端没有隧道消息实现：包裹的命令在 REST 返回 400，前端 WebSocket 因不支持的消息关闭 1008；未实现隧道协议或对其返回 `ECOMMAND_REJECTED`。

在 `/home/zakiu/km3` 执行，PostgreSQL 16 使用本机测试库和隔离测试 schema：

```text
cmake -S server -B /tmp/km3-m8-clear-server -DCMAKE_BUILD_TYPE=Debug -DKM3_SANITIZER=none -DKM3_BUILD_TESTS=ON -DKM3_TEST_POSTGRES=ON -DKM3_PQXX_PREFIX=/tmp/km3-m3-pqxx-native/prefix -DKM3_TEST_DEVICE_BUILD_DIR=/tmp/km3-mainframework-m2-host
rc=0
cmake --build /tmp/km3-m8-clear-server -j2
rc=0
cmake --build /tmp/km3-m8-clear-server -j2  # common 白名单及测试变更后的增量重建
rc=0
ctest --test-dir /tmp/km3-m8-clear-server -R '^application_postgres$' --output-on-failure -V
rc=0; 1/1 CTest; 200 checks, 0 failures
ctest --test-dir /tmp/km3-m8-clear-server --output-on-failure -V
rc=0; 12/12 CTest; 752 checks, 0 failures; PostgreSQL process 51 checks
git diff --check -- server/src/application.cpp server/tests/test_application_postgres.cpp
rc=0
```

同目录日志为原始输出；外部原件位于 `/home/zakiu/km3-artifacts/M8/clear-server/`。测试只运行本机 mock 与本地数据库，不代表部署或现场验证。`/tmp/km3-mainframework-m2-host` 为既有 M2 mock 程序，process 测试检查其 SHA 未改变。
