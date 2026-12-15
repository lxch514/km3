# wtgahrs02a_reference 离线验收

入口：`test_wtgahrs02a_reference`。协议literal向量由独立算术多项式CRC生成后写死，不调用产品打包器生成期望；解码期望采用明确十进制/有理数。验证生产工厂拒绝、Unsupported无数据、无命令票据，以及纯换算或Missing/NoEcho/OverRange边界。无PTY，因为没有已核对目标事务。

原始命令/输出、hash及失败后修正记录：`/home/zakiu/km3-artifacts/M10/sensors/`。独立性限制：literal解码依据仍来自源项目而非厂家原件；不能用通过结果把 unverified 改为 verified。
