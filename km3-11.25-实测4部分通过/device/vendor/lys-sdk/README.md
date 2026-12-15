# 六叶树 USBCANFD-Mini SDK 固定快照

来源：用户提供的 `/home/zakiu/lys-sdk`，四个文件与 km2-x 提交
`a0176d7` 的 `THIRD_PARTY.md` 记录逐字节 SHA256 一致。许可证未附带，
用户 2026-11-11 决定入库。完整来源和摘要见仓库根 `THIRD_PARTY.md`。

此目录只有原样的头文件和三个 AArch64 库，不编译、不修改厂家代码。
宿主测试使用注入函数表或专用假 SDK/假 USB 动态库；真 SDK 只在 AArch64 构建启用。
共享库使用 `liblyscan.so` 和目标机系统 `libusb-1.0.so.0`，不用非 PIC
的静态库构建共享库。运行时设置版本目录的库路径，不安装到系统目录。

SDK 头文件没有线程安全或调用完成时间保证。后端所有 SDK 调用共用一把
进程锁，接收只用 `waitTime=0`；锁的准入超时不取消已进入的 SDK 调用。
进程内的另一模块不能在 SDK 卡顿期间保证发送周期。台架须用各模块独立
辅助进程隔离故障，不能把假后端统计当成真实 SDK 的时间保证。

静态分析发现此快照的 type 43 `LCAN_BoardInfoGet` 调用
`QDeviceUsbCanFd2::getBoardInf`，该函数未写 `serialNumber[20]`。
另一个内部 `getDeviceInf` 函数填充硬编码常量，不是唯一硬件身份。
实际身份由 km3 的公开 USB 句柄桥读取：仅在同线程 SDK Open 范围内捕获
SDK 实际 `libusb_open` 返回的句柄，再用标准 GET_DESCRIPTOR/STRING 请求严格读取
该句柄的 UTF-16LE USB iSerialNumber。没有独立枚举顺序配对、私有 SDK ABI 或
内部常量回退，也不把 USB 身份伪写进 SDK serialNumber。列举明确标记身份来源。
真实路径不调用 Mini 的可选 BoardInfoGet（可返回不支持或等待自定义查询）；旧注入
函数表无 USB 身份提供器时的 BoardInfoGet 读取和失败检查保持不变。
接受 1..63 字节 ASCII 身份，不截断；空格/控制符/问号/引号/反斜杠、非 ASCII、
畸形描述符、错误 VID/PID、多次打开、错误调用者或线程、空号、重号均拒绝。
缺少公开符号或加载绑定不受支持时，在调用 SDK Open 前报错，不伪报 0 块。
真实模块是否提供稳定且不同的 USB 序列号尚未实测，缺失或重复仍阻塞真实打开。

二进制还显示 SDK Open 内部会调用 libusb_reset_device；列举是 CAN 只读操作
（无 CAN 初始化/启动/发帧），不能宣传为完全被动的 USB 读取。新桥不主动 reset。
真实路径在 genuine libusb_open 前获取物理总线/端口链租约，已占用模块不会被
其它同协议 helper 打开/reset/close；拓扑只用于所有权，绝不替代串号绑定。

跨进程辅助进程必须共用配置的 `ownership_directory`，例如
`/data/km3/hwtools/lys-ownership`。该目录预先创建，属运行用户所有，权限 0700；
不得按会话、轴、版本分别创建，也不得在进程存活期间清理、移动或替换租约文件。
真实 SDK 不允许空目录配置；假 SDK 的既有进程内测试可显式不启用文件租约。
后端在发现前取得序列号身份租约。真实 USB 桥对 SDK 传入的 device 指针调用公开
libusb_get_bus_number/get_port_numbers，**在 genuine libusb_open 前**非阻塞取得
总线/端口链 flock；元数据错误或缺少拓扑时不交付 open 成功，SDK 不得进入 reset。
物理租约覆盖整个 SDK 所有权，直到成功 Close 或进程死亡；Close 失败保留锁。
SDK Close 本身也会 reset，租约在其完成后才释放。发现阶段已交给 SDK 的句柄若
最终 SDK Open 失败，保守隔离物理端口直到进程死亡，不猜测 SDK 是否已清理。
真实路径不按跨进程 devIndex 锁跳过扫描：重枚举后序号会漂移，旧序号不能保护物理卡。
已持有物理端口的卡在实际打开前拒绝，目标扫描可继续找另一卡；只读列表不隐瞒忙卡。
注入 BoardInfo 假 SDK 的既有类型/索引租约路径保持不变。
扫描仍检查所有可访问的卡是否重号，打开后再次核对完整序列号，无索引回退。
同进程 SDK 管理器仍以 index 保存对象；运行中热插拔不支持同进程双卡重新发现，
部署要求各轴独立 helper；所有真实 helper 须使用本物理租约协议，不能混用旧工具。
符号链接、可被其他用户改写的目录、非普通锁文件、硬链接、错误内容或替换
过的租约命名空间均拒绝。锁文件持久保存版本标记，进程死亡后无需按 PID
猜测过期状态，内核自动释放 `flock`。这些锁只协调遵循同一目录和协议的进程，
不能阻止其它直接调用 SDK/libusb 的程序；底层 USB 声明/枚举能力仍由 SDK 决定。

可选原始帧回调在 SDK 锁外执行，默认关闭。发送分别记录尝试和返回（尝试
事件不表示已进入 SDK），接收在过滤前记录每个原始帧，包含 ESI、原始标志、
DLC 和最多 64 字节，非法 DLC 不会导致越界读取。回调异常只记计数，不重发。
回调在所属辅助进程的普通线程同步执行，日志慢会影响本轴，不能声称硬实时。

启动绑定另外验证 SDK 的标准 ELF64 libusb_open JMP_SLOT 实际指向本桥，
不能用 dlsym 的查询结果代替真实调用槽。解析只读且受 PT_LOAD/动态表/字符串/
符号索引/重定位长度边界约束，不读取私有 SDK 对象、不写 GOT。
本机 glibc 重开已加载库的 NOW 标志未强制原惰性槽绑定；ARM helper 因此在
任何 SDK API/IPC 前自动一次自 exec，给该进程设置 LD_BIND_NOW=1，PID、argv、
fd198 保留；失败非零退出。环境标志本身不放行，仍检查实际槽。
独立 once 同步发布 genuine USB open 和 SDK 映射，foreign 调用可在首次
RealLysSdk 前透明转发，也可与完整准备并发；不依赖 SDK 准备完成来转发。
