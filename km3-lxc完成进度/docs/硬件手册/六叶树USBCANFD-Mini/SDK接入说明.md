# SDK 接入说明

> M13 旧双卡/严格串号路径的历史说明。M14 用户已纠正为[一块USBCANFD-2的两个口](../六叶树USBCANFD-2/README.md)，单设备允许空串号，两个通道共享同一owner/helper；本页旧双卡隔离结论和强制串号条件不适用于M14。当前规则、共享SDK故障与现场步骤见M14报告和现场手册。

## 接口与来源

SDK 在 `device/vendor/lys-sdk/`；头文件 `include/lyscan.h`，ARM 库由该目录归档说明登记。
HAL 为 `device/include/km3/hal/lys_can_device.hpp` / `device/src/hal/lys_can_device.cpp`。
使用 `km3::LysConfig`、`MakeLysCanDevice`，业务驱动只借用 `ICanDevice`。
宿主注入 `LysSdk` 函数表，不加载 ARM 真库。
原始四文件 SHA256 和“许可证未附，用户决定入库”的授权记录见 vendor README / THIRD_PARTY。

`LysConfig` 指定 `logical`、`serial`、device_type=43、channel=0，以及独立的 Classic/Fd 模式。
P65 为 Fd、仲裁1 Mbit/s、数据5 Mbit/s；示例时序字0x01400106 / 0x00800001及BRS
来自 SDK 示例 / 用户给定 km2 上位机经验，产品手册只证明支持相关范围，不能把时序字标为产品手册事实。
PMMP4010B 为 Classic 1 Mbit/s。两块卡均channel0，不能以channel1代替第二块卡。

## 枚举与严格身份绑定

`EnumerateLysModules` 逐 devIndex 尝试 SDK Open、读取确切句柄的 USB 身份、立即关闭，
不初始化通道、不发帧；注入旧函数表才调用 BoardInfoGet。
配置序列号为空、未找到匹配或存在多个相同号均拒绝打开；不回退到不稳定devIndex。

给定 type43 SDK 的 `LCAN_BoardInfoGet` 分派到 `QDeviceUsbCanFd2::getBoardInf`，
没有写 `serialNumber[20]`；内部另有硬编码序列号，不能用于唯一绑定。四个原始文件未改。
现在真实后端使用 **USB iSerialNumber** 作为明确标注的身份来源：在现有 SDK 锁内、
同线程 Open 范围中捕获 SDK 调用公开 `libusb_open` 所打开的**确切句柄**，校验设备指针和
VID/PID 3068:0009，再通过公开 `libusb_control_transfer` 的标准 GET_DESCRIPTOR/STRING
请求读取完整 UTF-16LE 描述符并严格转为 ASCII。它不独立枚举 USB 后按顺序猜 devIndex，
不调用私有 SDK 方法，不伪填 BoardInfo serialNumber。真实 USB 提供器不调用
BoardInfoGet：该可选 getter 对 Mini 不受支持且可能等待自定义 USB 查询，不能作为
标准 USB 身份的前提。旧注入函数表没有 USB 提供器时，仍调用并严格检查 BoardInfoGet；
没有“调用失败但忽略返回值”的旁路。

身份只接受 1..63 字节，不截断；空格/控制符、非 ASCII、问号、引号、反斜杠、描述符
畸形/缺失/错误、错误 VID/PID、多次 open、错误调用者/线程或未捕获句柄均导致错误。
问号拒绝也避免与 libusb ASCII 帮助函数的 Unicode 替代字符混淆；实现直接解析标准
UTF-16LE 描述符，不采用该有损帮助函数。串号上限与既有台架 C ABI 的 64 字节数组一致；
SDK BoardInfo 路径依然最多 20 字节。租约文件名用完整串号的十六进制，63 字节时也小于 255。

加载支持范围是独立启动的 helper 和已验证的依赖顺序。缺少真实 libusb 符号、实际绑定
不是本桥、或 genuine 函数归属不一致时，**SDK Open 前报错**，不能把错误报成无模块。
Open 成功但身份失败时仍检查 SDK Close，且禁止 CAN 初始化/发帧；发现和最终重开均验证身份。
完整扫描的重号检查、跨进程串号租约和 Close 失败隔离保留。

真实模块的跨进程所有权使用公开 `libusb_get_bus_number/get_port_numbers`，在 genuine
libusb_open 前锁定 SDK device 指针对应的物理端口链，不依赖易漂移的 devIndex。
物理端口元数据缺失/错误时不打开；忙端口在 USB open/reset 前拒绝。目标扫描仍继续
寻找另一块卡，列表遇忙则报忙，不能虚报 0 块。串号仍是唯一绑定权威，端口信息绝不写进
serial 配置或作为身份回退。物理租约持续到成功 SDK Close 或进程死亡，Close 失败保留。
当 SDK 已拿到句柄却最终 Open 失败时，保守保留端口直到进程死亡。底层 fd 的 flock
在异常退出时由内核释放，不用 PID 猜测。注入 BoardInfo 假 SDK 的原索引租约测试不变。
各真实 helper 必须共享原稳定 ownership_directory 并支持同一物理租约协议，不能混用旧工具。
该协议只协调合作程序，不阻止非合作的直接 libusb/SDK 客户端。

同进程 SDK 管理器按 index 保存对象；不承诺运行中热插拔后的同进程双卡发现可用。
部署仍是每轴一个独立 helper，另一 helper 可在枚举次序交换后靠物理租约避开已占用卡。

**尚未连接真实模块验证 USB iSerialNumber 是否存在、稳定且两块不同。**
现场仍须逐块单插登记，重插复核，再双卡检查。空号/同号等情况必须停在身份门禁，
联系厂家核实 USB 身份支持，不能按 devIndex 或 USB 地址回退。

静态二进制显示 SDK Open 在 0x27190、Close 在 0x27364 调用 `libusb_reset_device`。本接口“只读”指
不初始化/启动 CAN、不发送 CAN 帧，**并非完全被动 USB 读取**；桥只增加标准描述符读，
没有额外 reset。物理端口租约在 genuine USB Open 前获取；元数据失败时只关闭新开的元数据句柄并
置空 SDK 输出，再返回 USB 错误，使 SDK 失败清理跳过 reset/close，不能扰动另一协作进程的模块。
既有 SDK 与桥的 USB 请求均可能阻塞；2 ms 调用预算是事后度量，不是取消 USB 调用的时限。

原始离线证据：外部 `M13/lys/` 的 BoardInfo/vtable 审计，以及
`M13/serial-public-probe/` 的实际 PLT/构造函数和假动态库加载取证。
公开接口依据：[libusb 1.0.26 头文件](https://github.com/libusb/libusb/blob/v1.0.26/libusb/libusb.h)、
[字符串实现](https://github.com/libusb/libusb/blob/v1.0.26/libusb/descriptor.c#L1002)。
这些软件证据不代替实物序列号或真实 SDK 耗时验收。

## 并发、超时和收发

头文件及 SDK README 未承诺线程安全，所有 SDK 调用经过进程级互斥。
Receive使用waitTime=0轮询；有锁准入预算和调用完成后的超预算观测。
成功列出后附加 `sdk_timing_json`：`calls`、`admission_timeouts`、`overruns`、`max_hold_us` 和 `hold_histogram`；八个桶依次为 ≤1、≤10、≤50、≤100、≤500、≤1000、≤2000、>2000 µs。它是列表时对已完成调用的观测，挂起调用尚未完成不计入耗时统计，不能作为真实插卡 TX/RX 的硬上界。
**供应商已进入的调用不能被锁超时取消，没有deadline参数，不能证明调用耗时上界。**
同进程一把锁意味着一个卡住的调用可能阻止另一轴 SDK 调用；独立轴线程本身不能排除此风险。
本轮不能将假 SDK 的时间分布描述成真库的双卡实时保证；应以总报告的隔离验证和限制为准。
发送返回仅为 SDK 接受，不能视为电机收到；失败或超时不自动重试，结果为 Unknown。
ESI/错误被动、错误帧、非法长度或不匹配接收过滤不能作为正常电机反馈。

## 链接与部署

真库仅 ARM，宿主不链接。`liblyscan.so` 依赖未解析 `libusb_*`，
运行时需系统 `libusb-1.0.so.0`；SDK附带非PIC的 `libusb-1.0.a` 不能塞入共享库。
台架使用 `/data` 版本目录和启动脚本库路径，不安装系统库，不改CAN接口或正在运行的km3服务。

## 实际调用绑定与早期转发

不能把 RTLD_DEFAULT 或 dlsym(handle) 的结果当成 SDK 的实际调用目标。已先行
RTLD_LOCAL/DEEPBIND 加载的 SDK 可能把自身 PLT 永久绑定到 genuine USB，稍后
C ABI 的公开 hook 虽可查询到，却不会被 SDK 调用。后端现在只读解析标准 ELF64
的 PT_LOAD、PT_DYNAMIC、dynsym/dynstr、JMP_SLOT，并验证唯一 libusb_open 槽
确实指向本桥。所有地址/长度/索引和字符串边界均检查，无 GOT 写入、私有 SDK ABI
或预检 SDK 调用。未解析、错误目标或不支持布局均在 SDK API 前拒绝。

已实测 glibc 对已加载的 startup-lazy SDK 使用 dlopen(NOW)，包括 NOLOAD，
未使实际槽即时解析。默认 ARM helper 因此在 main 最早阶段自动一次自 exec，
仅为自身设置 LD_BIND_NOW=1；保留 PID、argv 和非 CLOEXEC 的 fd198。重启前
不调用准备、SDK/USB API 或 IPC。exec 失败明确非零退出；标志为1后仍必须通过
实际槽验证。直接动态调用者须已有可验证的绑定；DEEPBIND 标志本身不是拒绝依据，
与普通加载公开状态相同且实际槽指向 hook 时可以支持。

早期 foreign libusb_open 转发不运行完整 SDK 预检，而由独立 std::call_once 解析
和同步发布 genuine 原函数及 SDK 归属；这些值随后不改写。完整 SDK 准备与 foreign
转发可并发。假 DSO 测试精确断言准备前成功0、失败-7和10000次并发返回值，
并在 TSan 下检查首次发布/首次完整准备。SDK 非作用域/错误线程调用仍在 genuine
open 前拒绝。以上只证明软件路径；未连接真实 USB 模块。
