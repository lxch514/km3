本地编译早期失败摘录（来自本次工具返回；没有修改 common 或生产源码）：

1. 绝对仓库 include 路径尝试 rc1：

```text
/usr/bin/aarch64-linux-gnu-g++ ... -I/opt/docsagent/common/include ...
fatal error: km3/security.hpp: 没有那个文件或目录
fatal error: km3/error_code.hpp: 没有那个文件或目录
```

独立 `-E -v` 排查同样 rc1，cc1plus 明确输出：

```text
ignoring nonexistent directory "/home/zakiu/km3/common/include"
```

2. 改为 `-Icommon/include` 后，全量 `-Werror` 尝试 rc1，现有 common/source 的 OpenSSL 3 P-256 API 弃用警告被升级：

```text
common/src/security.cpp:104:44: error: EVP_PKEY_get0_EC_KEY is deprecated
common/src/security.cpp:105:57: error: EC_KEY_get0_group is deprecated
common/src/security.cpp:106:49: error: EC_KEY_get0_group is deprecated
common/src/security.cpp:107:25: error: EC_KEY_check_key is deprecated
cc1plus: all warnings being treated as errors
```

3. 最终限定 `-Wno-error=deprecated-declarations`，其余仍 `-Werror`，构建 rc0。完整最终 argv、stdout、stderr 和起止时间保存在同目录 `build-arm64-final.json/.stdout/.stderr`。新签名器没有编译警告。没有尝试部署或板端运行来规避本地失败。
