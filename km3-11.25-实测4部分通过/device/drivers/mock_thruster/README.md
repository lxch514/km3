# mock_thruster

纯软件模拟 thruster，source=mock。没有硬件手册、寄存器、厂家协议或实物 verified 宣称；对象字典为空。
只允许绑定 bus.mock 的 software 端点，禁止提供物理HAL。实例名、地址、限值、确认依据和停止批准来自 instances[]。
registration.json 由构建层自动聚合，无需修改core/rt中央白名单。软件反馈只用于演示与离线验收。
