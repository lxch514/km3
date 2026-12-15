# sht30_rs485 离线验收

入口：`test_sht30_rs485`。协议literal向量由独立算术多项式CRC生成后写死，不调用产品打包器生成期望；解码期望采用明确十进制/有理数。PTY真实串口HAL验证分片、CRC、错地址、短帧、超时、无重试、量程无效后恢复、last-good/年龄/host receive；不访问物理端口。NVVV的PTY统一使用明确8N1测试夹具，不能证明物理8E1互通，串口来源冲突保留。

原始命令/输出、hash及失败后修正记录：`/home/zakiu/km3-artifacts/M10/sensors/`。独立性限制：literal解码依据仍来自源项目而非厂家原件；不能用通过结果把 unverified 改为 verified。

新增独立复核：显式比例、test-only编译门、生产类型无采样能力；不同新帧在seq溢出拒绝后，typed last_good/raw/time/seq保持不变。测试比例改为乘法后，非精确二进制浮点按明确1e-5数值容差比较，非协议/现场精度容差。
