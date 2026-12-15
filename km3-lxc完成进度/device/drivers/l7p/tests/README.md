# 离线验收

`test_l7p` 通过新建PTY模拟下游，执行真实 `SerialRs485Device`（PseudoTerminal方向模式）和Modbus codec。夹具直接以手册字节/寄存器和独立整数CRC oracle响应；100rpm×0.6m/rev÷60=1m/s 是固定数学期望。绝不开真实端点，线程随夹具析构join，所有PTY FD随对象析构关闭。

`test_l7p_bench` 把台架会话（`tools/bench_l7p_session.cpp`）接到同一个PTY夹具上，只喂菜单输入串：缺开关时整场FC06计数必须为0（菜单3/4/5与退出路径都算），只给一个开关也一样；型号样例文件解析出来必须未批准，往样例里补 `stop_policy_approved` 必须被当未知键拒绝；未批准的实例连工厂都过不去，一帧不发。

`test_port_modbus` 额外覆盖共享FC01/02/03/05/06/10、手册固定黄金帧、CRC/地址/功能/echo/padding、超时、异常帧和host termios波特率9600/115200。切换测试只重新配置PTY主机端，不发设备通信参数写入，不证明L7P参数保存、掉电或真实高baud通信。

运行命令见本驱动README。ASan/TSan分别以 `-DKM3_SANITIZER=address`、`thread` 配置独立目录；本机aarch64直接跑二进制即可，本例两套均无报告。

原始输出、失败和重试都在 `/home/zakiu/km3-artifacts/M10/l7p/`。`verification.json`记录实际命令与rc；没有板端/机械/带载证据。本轮未跑旧km2设备程序。
