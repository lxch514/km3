# 好盈 ESC CAN 通讯协议 B04.1.12

| 项 | 值 |
| --- | --- |
| 厂家 | 好盈科技（HOBBYWING） |
| 文档号 | B04.1.12 |
| 适用范围 | 好盈 CAN 数字油门电调（HW-XIUGAI 版） |
| 原文页数 | 36 |


## 第 1 页

**Hobbywing ESC CAN Protocol**

B04.1.12

**好盈科技电子调速器 CAN 通讯协议**

B04.1.12

2023/05/15

## 第 2 页

**目录**

- 版本修订 — 第 4 页
- 1. 范围及版本定义 — 第 6 页
- 2. 术语 — 第 6 页
- 3. 参考文档 — 第 6 页
- 4. 协议定义 — 第 6 页
- 4.1. HW-UAVCAN 协议 — 第 6 页
  - 4.1.1. 概念 — 第 6 页
  - 4.1.2. ID field — 第 7 页
  - 4.1.3. CAN Payload — 第 8 页
- 4.2. CAN 电调工作机制 — 第 9 页
  - 4.2.1. 功能 — 第 10 页
  - 4.2.2. 总线带宽 — 第 10 页
- 4.3. 数据帧类型列表 — 第 10 页
  - 4.3.1. ID 域分配 — 第 10 页
  - 4.3.2. 数据帧类型表 — 第 11 页
- 4.4. 数据帧类型说明 — 第 13 页
  - 4.4.1. CAN Test(20000) — 第 13 页
  - 4.4.2. MSG Control(20010) — 第 13 页
  - 4.4.3. ESC Thr Ready Control(20012) — 第 14 页
  - 4.4.4. FRAME_MSG_GET_ESC_ID (20013) — 第 15 页
  - 4.4.5. FRAME_SET_ID_MODE(20014) — 第 15 页
  - 4.4.6. MSG1(20050) — 第 16 页
  - 4.4.7. MSG2(20051) — 第 17 页
  - 4.4.8. MSG3(20052) — 第 18 页
  - 4.4.9. RawCommand(20100) — 第 18 页
  - 4.4.10. MSG Accel(20150) — 第 19 页
  - 4.4.11. MSG Gyro(20151) — 第 20 页
  - 4.4.12. BrushEsc MSG 1(20200) — 第 20 页
  - 4.4.13. RawCommandB(20250) — 第 21 页
  - 4.4.14. DLK MSG1 (20800) — 第 21 页
  - 4.4.15. DLK MSG2(20801) — 第 22 页
  - 4.4.16. Set Id(210) — 第 22 页
  - 4.4.17. Set Baud(211) — 第 23 页
  - 4.4.18. Set Led(212) — 第 24 页
  - 4.4.19. Set Rotation(213) — 第 25 页
  - 4.4.20. Set/Get Freq(214) — 第 25 页
  - 4.4.21. Throttle Select(215) — 第 26 页
  - 4.4.22. Self Test(216) — 第 27 页
  - 4.4.23. Set Angle(217) — 第 27 页
  - 4.4.24. Accel-Gyro Configuration(218) — 第 28 页
  - 4.4.25. Brush Esc Configuration(219) — 第 29 页
  - 4.4.26. Ser Set Id(220) — 第 30 页

## 第 3 页
  - 4.4.27. ESC_Fault_Data(221) — 第 31 页
  - 4.4.28. ESC Information(240) — 第 31 页
  - 4.4.29. Maintance Information(241) — 第 32 页
  - 4.4.30. Get Major Configuration(242) — 第 32 页
- 5. 附件 — 第 34 页
- 5.1. CRC support： — 第 34 页
- 5.2. float16 support： — 第 35 页

## 第 4 页

**版本修订**

```text
    版本           日期                               描述                 作者
    00.01      20180518   初版                                         沈泽
                          1：设置 ID，默认 ID 更改为 0x7D，默认 ID 下，不自动上报
    00.02      20180526   数据                                         沈泽
                          2：增加角度设置帧 110；
                          1：增加供应商信息服务帧 200；
    00.03      20180604                                              沈泽
                          2：增加供应商固件升级服务帧 201；
                          1：详述 CAN 油门数据格式，
    00.04      20180613   2：CAN TEST 命令增加 OP 位，控制 TEST 模式的启动与停止。     沈泽
                          3：简述 CRC 计算与数据签名计算。
 CAN‑03.3.04   20180621   1：首次对外发布版本, 只更改一些定义，没修改协议内容                Peter
                          1：文档数据帧格式化整理(对所有指令)
                          2：部分指令做变更
                            a：设置灯色保存/闪烁位格式变更（格式统一化）
                            b：硬件信息格式变更
                            c：软件信息格式变更
 CAN‑03.4.00   20180716     d：保养信息格式修正                               沈泽
                          3：增加六轴传感器配置帧（加速度计，陀螺仪）
                          4：增加 CAN 硬件层配置说明（见协议定义章节）
                          5：增加 Get Major Configuration 帧
                          6：增加定位角度校准
                          7：增加角度定位使能
                          1：更改 CAN 数字油门与 PWM 油门映射范围
                          2：增加有刷电调配置帧 Brush Esc Configuration
 CAN‑03.4.01   20180814                                              沈泽
                          3：增加有刷电调数字油门数据帧 Raw Command2
                          4：更改 MSG1，MSG2，MSG BrushEsc 为 0x1F
                          1：增加电机停转角度查询指令
 CAN‑03.4.02   20181011   2：增加 MSG3 附加消息帧                            沈泽
                          3：更改上报速率设置命令，支持到最慢 1HZ 和禁止上报
                          1：增加 DATALINK 数据传输帧 DLK MSG1
 CAN‑03.4.03   20181018                                              沈泽
                          2：增加 DATALINK 数据传输帧 DLK MSG2
 CAN‑04.1.01   20181217   1：重新规划分类所有数据帧类型结构                          沈泽
                          1：修正模拟与数字油门的相关内容说明(支持双油门)
 CAN‑04.1.02   20190522                                              沈泽
                          2：增加 MSG Control 广播帧命令
                          1. 解决灯色应答帧与发送数据不一致问题
                          2. 增加 FRAME_MSG_GET_ESC_ID 查询 ID 及油门通道广播
 CAN‑04.1.03   20191217                                              甘华
                             帧命令
                          3. 增加 FRAME_SER_GRT_ID 设置 ID 及油门服务帧
```

## 第 5 页

1. MSG1 状态 bit13 增加 CAN-MCU 与 TI-MCU 串口通信异常标志位2. 增加设置电机转向命令说明注意事项

```text
CAN‑04.1.04   20191231     3. 增加数据上报关闭命令注意事项说明                        甘华
                           4. 增加设置角度命令说明注意事项
                           5. 增加获取电调 ESC Information 命令应答数据帧类型
                              定义
CAN‑04.1.05   20200229     1. MSG1 增加方向标志位 bit9                       甘华
                           2. MSG1 电机断相增加上桥开路检测合并在 bit6 中
                           3. 自检不通过时 A、B、C 三相状态统一会在 bit6 中更
                              新
                           4. CAN 命令设置参数增加写入失败成功判断，电调保
                              存失败时，上位机提示写入失败
CAN‑04.1.05   20200303     1. MSG1 增加状态说明                             甘华
                           2. 转向命令、灯色命令、定位校准命令增加说明
CAN‑04.1.06   20200413          1. 修改保养时间单位为分                         甘华
                                2. 增加恢复默认参数灯色异常和油门输出说明
                                3. 更改停转标志位说明错误
CAN‑04.1.07   20210806     1.   增加广播帧                                 范俊伟
                                 4.4.4.FRAME_SET_ID_MODE(20014)
                                可通过此指令设置设置 ID 的模式
CAN‑04.1.08   20210816     1.增加广播帧                                    范俊伟
                               4.4.3.ESC Thr Ready Control(20012)
                                为电调启动命令指令
                           2.修改广播帧
                               4.4.5.FRAME_SET_ID_MODE(20014)
                            此指令增加电调是否使用启动命令数据位
CAN‑04.1.09   20210824     1.广播帧 ESC Thr Ready Control(20012) 和       范俊伟
                                 FRAME_SET_ID_MODE(20014)
                          的应答增加一位，用于区分是电调应答还是广播帧指令
CAN‑04.1.10   20220214     1、增加电调故障数据读取操作的服务帧                         范俊伟
                               4.4.27.ESC_Fault_Data(221)
CAN‑04.1.11   20221118              1、增补了硬件唯一码的解释说明                   陈侠
CAN‑04.1.12   20230515           1、将 MSG2 中的电调输入电压、母线电流的              陈侠
                         数据类型由 float16 修改为 uint16
```

## 第 6 页

### 1. 范围及版本定义

1：本文主要描述了电调（ESC）与外部设备通讯的协议。

2：CAN 协议版本定义为：CAN‑00.0.00，最前面的 00 为 CAN 协议大版本号，中间的 0 为 CAN 协议的小版本号，最后的 00 为非 CAN 协议功能改变引起的进版需求。

### 2. 术语

**表 2-1     文档术语**

| 术语 | 解释说明 |
| --- | --- |
| ESC | electric speed controller 电子调速器 |
| CAN | Controller Area Network 控制器局域网络同时是一种通讯协议。 |

### 3. 参考文档

**《CANBUS 规范 v2.0+中文版.pdf》**

### 4. 协议定义

#### 4.1. HW-UAVCAN 协议

HW-UAVCAN 协议基于标准 CANBus 2.0B 协议，基于 29bit 的扩展帧数据帧。HW-UAVCAN 硬件层配置情况

| CAN_SJW | CAN_SJW_1tq |
| --- | --- |
| CAN_BS1 | CAN_BS1_4tq |
| CAN_BS2 | CAN_BS2_1tq |
| SamplePoint | 83.3% |
| BusCloclError | 0% |

##### 4.1.1. 概念

1：Message 帧 - 是广播帧，所有的节点都能够接收到此消息。

2：Service 帧 - 是非广播帧，指定节点 ID，节点发服务请求的时候要求有服务应答。

注：所有的传输帧均包括单帧与多帧。

## 第 7 页

##### 4.1.2. ID field

在 HW-UAVCAN 协议中，我们只用到了 CANBus 中定义的数据帧，所有的数据通过数据帧来传输；我们将数据

**帧定义成以下格式：**

针对于 ESC 的 CAN 总线通讯应用，目前只用到了 Message frame 和 Service frame，因此下文不会涉及到Anonymous message frame 的解释。

**位定义名词解释**

```text
      位定义                                                解释说明
                                                                    优先级                 数值
                       1：Priority 表示 CAN 数据帧优先级。                    HIGHEST             0x00
                       2：优先级数值范围为 0~31。                              HIGH               0x08
      Priority
                       3：优先级最高为 0，最低为 31。                           MEDIUM              0x10
                       4：HW-UAVCAN 定义优先级如右表格。                        LOW                0x18
                                                                    LOWEST              0x1F
  Message type ID      Message type ID 的范围从 0~65535,包含 0 和 65535。
   Service type ID     Service type ID 的范围从 0~255,包含 0 和 255。
                                                                0           表示数据帧为 Message 帧
Service not message    表示该数据帧的类型
                                                                1            表示数据帧为 Service 帧
                                                                0       表示该帧是 Response 应答帧
Request not response   表示该数据帧是请求帧或是应答帧
                                                                1          表示该帧是 Request 请求帧
                       1：Node ID 由 7bit 组成，其中 0 是保留 ID，代表一个未知的节点。
                       2：Node ID 取值为 1-127，包含 1-127，其中 126，127 是保留 ID。
                       3：Node ID 分为 Source Node ID 和 Destination Node ID。
```

Node ID

4：Source Node ID 表示节点自身的 ID。

5：Destination Node ID 表示对方的节点 ID。

6：只有 Service 帧才会有 Destination Node ID，需要应答。

## 第 8 页

##### 4.1.3. CAN Payload

CANBus2.0B 规定 CAN 总线传输每一帧数据最多 8Byte，HW-UAVCAN 协议规定，将 8Byte Payload 划分为两部分，包含 Transfer Payload 与 Tail byte，如下图所示：

有些数据包有效数据可能会超过 7Byte，HW-UAVCAN 协议规定，不超过 7Byte 数据帧采用 Single frame Transfer格式传输，超过 7Byte 数据帧采用 Multi frame Transfer 格式传输，以下是对 Single frame Transfer 与 Multi frame Transfer的定义。

Single frame Transfer：单帧传输用来处理传输的数据不超过 7 个字节的数据流。

Multi frame Transfer：多帧传输用来处理传输的数据超过 7 个字节的数据流，此处引入 2 个概念：

 CRC

 翻转位如下图所示，CRC 是计算所有的 payload 数据的，并且需要添加数据签名（Signature）。

注：带数据签名的 CRC 计算方式如上图所示，在有效数据(N bytes of payload)前加上 64bit 的数据签名值，然后调用附录给定的 CRC 算法对 Signature Byte0 至 Payload Byte N-1 进行校验计算，用户计算此 CRC 值时调用附录算法

**时，按照以下顺序调用即可：**

添加 64Bit 数据签名：SignatureCrc = crcAddSignature(0xFFFF, SignatureValue);

添加 Payload 段数据：CRC = crcAdd(SignatureCrc, NBytesOfPayload, N);

Multi frame Transfer 数据帧传输格式：

## 第 9 页

**名词解释**

```text
      名词                                            解释说明
     数据帧             1：CAN 单次能够发送的数据流，最多可传输 8 个字节。
     数据包             1：一包数据可能包含多个数据帧，帧数由传输的数据量决定。
 Transfer Payload    1：每帧数据帧传输的有效数据，0~7 字节。
    Tail byte        1：每帧数据帧中 Payload 最后一个字节，附加的协议层字段信息。
                     1：对于每一个不同的数据帧类型，都有一个 64Bit 的数据签名值。
    Signature        2：对于一包数据需要多帧传输时，需要使用此签名值参与 CRC 校验。
                     3：每一个数据类型的具体数值见电调通讯章节数据帧类型表。
                     1：对于 Single frame transfer，start of transfer 位永远为 1。
```

**Start of transfer**

2：对于 Multi frame transfer，如果当前帧是数据包的首帧，该位为 1，否则为 0。

1：对于 Single frame transfer，End of transfer 这一 bit 位永远为 1。

**End of transfer**

2：对于 Multi frame transfer，如果当前帧是数据包的最后一帧，该位为 1，否则为 0。

1：对于 Single frame transfer，Toggle bit 这一位永远为 0。Toggle bit

2：对于 Multi frame transfer，数据包的首帧该位为 0，此后每发一帧该位翻转一次。

```text
                     1：数值范围 0~31。
   Transfer ID       2：对于相同 Data Type ID 的数据，每发送一包数据，Transfer ID 加 1，0~31 循环累加。
                     3：对于同一包数据中的多个数据帧，该值不变。
```

#### 4.2. CAN 电调工作机制

所有 ESC 用 CAN 总线连接，连接方式常用 T 型拓补与星型拓补；输入油门可以使用 PWM 模拟油门或者使用 CAN数字油门，可设值 PWM 油门和 CAN 油门哪个优先使用，如设置 PWM 油门优先，则优先使用 PWM 油门，当 PWM油门异常但 CAN 油门正常，则自动切换到 CAN 油门，若 CAN 油门也异常，则认为油门异常。

## 第 10 页

##### 4.2.1. 功能

|  | 电调拥有自己的唯一序列号（SN）。 |
| --- | --- |
|  | 电调上电自动自检，发送自检查询命令可查询自检状态。 |
|  | 支持电调节点 ID 设置。 |
|  | 支持 CAN 总线速率设置。 |
|  | 数据上报速率可调节。 |
|  | 其它功能视具体电调型号而定。 |
|  | 模拟数字双油门输入 |

##### 4.2.2. 总线带宽

HW-UAVCAN 支持多种总线速率设置，可根据实际设备数目情况以及线材设置对应速率，最高 1MHz。

#### 4.3. 数据帧类型列表

##### 4.3.1. ID 域分配

广播帧 ID 值使用 UAVCAN 中定义的供应商使用 ID 区域[20000, 21000)。服务帧 ID 值使用 UAVCAN 中定义的供应商使用 ID 区域[200, 256)。

```text
数据帧类型         ID 范围          域长    ID 域类型                           说明
            [20000, 20010)   10     测试消息        用于电调及相关测试类消息
            [20010, 20050)   40   电调全局命令        用于电调全局命令(总线上所有电调需要同时响应处理的命令)
            [20050, 20100)   50   无刷动力消息        用于电调无刷动力相关消息
            [20100, 20150)   50   无刷动力命令        用于电调无刷动力相关命令
```

**广播帧**

| [20150, 20200) | 50 | 附加配件消息 | 用于电调上集成的附加配件消息(如 IMU 等，用于特定电调) |
| --- | --- | --- | --- |
| [20200, 20250) | 50 | 有刷动力消息 | 用于电调上集成的有刷动力消息(用于特定电调) |
| [20250, 20300) | 50 | 有刷动力命令 | 用于电调上集成的有刷动力命令(用于特定电调) |
| [20800, 20850) | 50 | DATALINK 消息 | 用于 DATALINK 设备的 CAN 消息 |
| [200, 210) | 10 | 供应商命令 | 用于电调厂商调试与维护的命令 |
| [210, 240) | 30 | 电调配置 | 用于电调可调参数的配置 |

**服务帧**

| [240, 250) | 10 | 电调信息 | 用于电调相关信息获取 |
| --- | --- | --- | --- |
| [250, 256) | 6 | 其它 | 暂保留 |

## 第 11 页

##### 4.3.2. 数据帧类型表

```text
                                                                        广播帧类型列表
    域类型                    帧类型                  帧 ID           签名码              优先级                                     数据帧描述说明
    测试消息                                       0x4E20        0x984e4905
                           Can Test                                             LOWEST         ESC 定时发送到 CAN 总线的累加计数数据帧，默认关闭。
[20000, 20010)                                 (20000)         cfcff292
                              MSG              0x4E2A        0x2beae6b5
                                                                                MEDIUM         电调全体调整命令，临时禁止/恢复数据上报
                            Control            (20010)        117d3222
                        ESC Thr Ready          0x4E2C
                                                               0X4E2C           MEDIUM         电调油门使能/失能
 电调全局命令                     Control           (20012)
[20010, 20050)          FRAME_MSG_             0x4E2D
                                                               0x4E2D           MEDIUM         查询 ESC ID 及油门通道
                         GET_ESC_ID           (20013)
                        FRAME_SET_I            0x4E2E
                                                               0x4E2E           MEDIUM         设置电调设置 ID 模式
                           D_MODE             (20014)
                                               0x4E52        0x0813b3e2
                             MSG1                                               LOWEST         ESC 上报当前电调转速、油门、状态数据
                                               (20050)        c4ad670e
 无刷动力消息                                        0x4E53        0x1675da01
                             MSG2                                               LOWEST         ESC 上报当前电调电压、电流、温度数据
[20050, 20100)                                 (20051)        c3b91297
                                               0x4E54        0x24919cd1
                             MSG3                                               LOWEST         ESC 上报当前电调附加数据(温度)
                                               (20052)        eb34ece9
 无刷动力命令                       Raw              0x4E84        0xbdf086c7
                                                                               HIGHEST         电调 CAN 数字油门命令
[20100, 20150)             Command             (20100)         9f6640ad
                              MSG              0x4EB6        0x0e699797
                                                                                LOWEST         ESC 上报加速度计 X-Y-Z 轴数据
 附加配件消息                      Accel             (20150)        84bb7e9e
[20150, 20200)                MSG              0x4EB7        0x9338c4f2
                                                                                LOWEST         ESC 上报陀螺仪 X-Y-Z 轴数据
                              Gyro             (20151)        c009a90c
 有刷动力消息                     BrushEs            0x4EE8        0x4877b468
                                                                                LOWEST         有刷电调实时数据
[20200, 20250)               MSG1              (20200)         58f4ae07
 有刷动力命令                       Raw              0x4F1A        0xd3771941
                                                                               HIGHEST         有刷电调 CAN 数字油门命令
[20250, 20300)            CommandB             (20250)         98f45cd0
                                               0x5014        0xafa243aa
                         DLK MSG1                                               LOWEST         DataLink 格式化转发串口电调数据转速，油门，状态位
DATALINK 消息                                    (20800)        d5ab0028
[20800, 20850)                                 0x5015        0x67022ef8
                         DLK MSG1                                               LOWEST         DataLink 格式化转发串口电调数据电压，电流，温度
                                               (20801)         cf46a7c3
```

---

## 第 12 页

```text
                                              服务帧类型列表
 ID 域          帧类型             帧 ID     签名码         优先级                     数据帧描述说明
                 MSG           0xC8    0x8c4acf8a
                                                    HIGHEST   消息命令
               Command         (200)    db0375cf
供应商命令           Upgrade        0xC9    0xada98653
                                                    HIGHEST   升级命令
[200, 210)     Command         (201)   b52de435
                 Debug         0xCA    0xe524989a
                                                    HIGHEST   调试命令
               Command         (202)   e0471097
                               0xD2    0xc323cb5e
                 Set ID                             MEDIUM    设置 ESC ID(伪服务帧)
                               (210)    9ec2b6f7
                               0xD3    0xed47dea0
               Set Baud                             MEDIUM    设置 CAN 总线速率
                               (211)   6da1d619
                               0xD4    0xb493bd48
                Set Led                              LOW      设置 LED 灯颜色
                               (212)    c0853ee5
               Set Rotor       0xD5    0x9d793111
                                                     LOW      设置电机转向
               Direction       (213)   d262ba68
                               0xD6    0x1fd04044
                Set Freq                            MEDIUM    设置 MSG1 / MSG2 数据上报频率
                               (214)   20983deb
电调配置                           0xD7    0x0c248faa
             Throttle Select                        MEDIUM    油门的信号源选择：PWM 油门或 CAN 油门
[210, 240)                     (215)    efe5e29a
                               0xD8    0xc48d4de6
                Self Test                           LOWEST    自检命令
                               (216)    1c5295df
                               0xD9    0x81d9b107
               Set Angle                            MEDIUM    设置电机停止时的偏转角度
                               (217)    61c28e0a
              Accel-Gyro       0xDA    0xa1ed58b0
                                                    MEDIUM    设置加速度计陀螺仪配置参数
             Configuration     (218)   897d7d5a
               Brush Esc       0xDB    0x1302d2cf
                                                    MEDIUM    有刷电调配置
             Configuration     (219)   8a1a5a71
                               0XDC    0xc323cb5e             设置 ESC ID 及油门通道(服务帧，需要知道具体的 ESC ID 才能设
               Ser Set ID                           MEDIUM
                               (220)    9ec2b6f7              置)
                  ESC          0xF0    0xd7fe2a21
                                                    MEDIUM    获取电调软硬件信息
               Information     (240)   2374089b
```

**电调信息**

```text
               Maintance       0xF1    0xb81dbd4e
[240, 250)                                          MEDIUM    获取维护保养信息。
              Information      (241)    c9a5977d
               Get Major       0xF2    0x1506774d   MEDIUM    读取主要配置信息
```

## 第 13 页

```text
                Configuration       (242)    a3930bfd
```

其它

```text
                 Reserved            --         --           --        暂保留
```

**[250, 256)**

#### 4.4. 数据帧类型说明

##### 4.4.1. CAN Test(20000)

**CAN Test 发送帧**

| CAN frame | Option | Count | Tail byte |
| --- | --- | --- | --- |
| 29bit message frame | payload[0] | payload[1~4] | payload[5] |

**CAN Test 应答帧**

| CAN frame | Option | Count | Tail byte |
| --- | --- | --- | --- |
| 29bit message frame | payload[0] | payload[1~4] | payload[5] |

**数据帧参数解释**

```text
       参数              数据类型                                                  描述
                                      0x00：节点 ESC 开启总线测试模式后定时上报使用该值
      Option             uint8        0xAA：开启节点 ESC 总线测试模式
                                      0x55：关闭节点 ESC 总线测试模式
                                      发送帧：0x00000000~0xFFFFFFFF 任意值
      Count             uint32
                                      应答帧：从 ESC 当前内部 Count 开始，每发一帧加 1
```

**说明：**

负载率（暂时认为是预留）

1：CAN Test 是总线通讯质量测试命令，广播帧，用户可在此模式下测试实际 CAN 总线通讯质量。

2：CAN Test 模式开启后，ESC 关闭其它数据的主动上报，单独连续 50Hz 发送 CAN Test 数据帧，数据帧包含 32bit的累加计数 Count，0~0xFFFFFFFF，循环累计。

3：CAN Test 模式开启后，发送关闭 CAN Test 模式，ESC 恢复开启 CAN Test 模式之前状态。

4：CAN Test 模式开启后，仅仅本次有效，掉电丢失，ESC 重新上电后默认关闭；

##### 4.4.2. MSG Control(20010)

**MSG Control 发送帧**

| CAN frame | Option | Command | Tail byte |
| --- | --- | --- | --- |
| 29bit message frame | payload[0] | payload[1~4] | payload[5] |

**MSG Control 应答帧**

```text
    CAN frame                    Option                  Command                   Tail byte
```

## 第 14 页

```text
29bit message frame       payload[0]             payload[1~4]              payload[5]
```

**数据帧参数解释**

```text
      参数              数据类型                                            描述
                                  0x00000000：电调收到命令后的应答包
     Command
                      Uint32      0x55555555：暂时关闭主动数据上报
```

(Option=0)

0xAAAAAAAA：立即恢复主动数据上报

**说明：**

1：MSG Control 是暂停/恢复主动数据上报指令，广播帧。

2：总线上所有电调均响应该指令，在需要的场合使用(如升级时先临时禁止总线所有电调的主动数据上报，可防止升级期间其它电调主动上报数据对升级数据造成干扰以及占用总线带宽影响升级效率问题)。

3：暂停主动数据上报指令后，锁桨功能设置角度（Set Angle）命令更改参数不生效！只有在恢复主动数据上报指令后，才能进行设置！

4：电调收到命令后会进行应答，应答的时间与当前电调自身 ID 有关(ID%32)，最大应答延迟为 32ms。

##### 4.4.3. ESC Thr Ready Control(20012)

**MSG Control 发送帧**

| CAN frame | Option | Tail byte |
| --- | --- | --- |
| 29bit message frame | payload[0] | payload[1] |

**Service frame 应答帧**

| CAN frame | Option | Reserve | Tail byte |
| --- | --- | --- | --- |
| 29bit message frame | payload[0] | payload[1] | payload[2] |

0x10F3008x

**数据帧参数解释**

```text
      参数              数据类型                                            描述
    Command                       0x55：ESC Ready Disable   电调油门失能
                      Uint8
     (Option)                     0xAA：ESC Ready Enable    电调油门使能
```

**说明：**

1：ESC Thr Ready 电调油门控制有效指令，广播帧。

2：总线上所有电调均响应该指令，所有电调收到电调油门使能命令后，油门立即响应；未收到油门使能命令或收到油门失能命令，电调油门失效，发送任何油门，电调不响应。

3：应答数据帧 Option 与发送数据帧 Option 相同

4: 应答帧以服务帧应答 ID：0x10F3008x x：代码电调 ID，

5：电调收到命令后会进行应答，应答的时间与当前电调自身 ID 有关(ID%32)，最大应答延迟为 32ms。

6：应答中 Reserve 位用来区分是电调应答还是广播帧指令

## 第 15 页

##### 4.4.4. FRAME_MSG_GET_ESC_ID (20013)

**FRAME_MSG_GET_ESC_ID 发送帧**

| CAN frame | Option | Tail byte |
| --- | --- | --- |
| 29bit message frame | payload[0] | payload[1] |

**MSG Control 应答帧**

| CAN frame | ESC node id | Throttle channel | Tail byte |
| --- | --- | --- | --- |
| 29bit service frame | payload[0] | payload[1] | payload[2] |

**数据帧参数解释**

```text
      参数              数据类型                                          描述
     Command
                      Uint8       0x00：查询 ESC ID 及油门通道
```

(Option=0)

**说明：**

1：FRAME_MSG_GET_ESC_ID 查询电调 ID 及油门通道命令为广播帧。

2：总线上所有电调均响应该指令，所有电调收到该帧后，都将自身的 ESC ID 及油门通道上发。

3：应答数据帧 Option 与发送数据帧 Option 相同

4：电调收到命令后会进行应答，应答的时间与当前电调自身 ID 有关(ID%32)，最大应答延迟为 32ms。

##### 4.4.5. FRAME_SET_ID_MODE(20014)

**FRAME_SET_ID_MODE 发送帧**

| CAN frame | Set_Id_Mode | Ready_Control | Tail byte |
| --- | --- | --- | --- |
| 29bit message frame | payload[0] | payload[1] | payload[2] |

**MSG Control 应答帧**

| CAN frame | Set_Id_Mode | Ready_Control | Reserve | Tail byte |
| --- | --- | --- | --- | --- |
| 29bit service frame | payload[0] | payload[1] | payload[2] | payload[3] |

**数据帧参数解释**

```text
      参数              数据类型                                          描述
                                  0x55：可直接通过广播帧设置 ID
```

**Set_Id_Mode         Uint8**

0xAA：需要在正常 0 油门下才能通过广播帧设置 ID

0x55：不需要启动命令就能驱动电调

**Ready_Control       Uint8**

0xAA：驱动电调之前必须发生启动命令

1：可通过此广播帧设置设置 ID 的方式，0x55 为可直接通过广播帧设置 ID，0xAA 为需要 0 油门时才能设置 id默认情况下为直接通过广播帧设置 ID

2：可通过此广播帧设置是否需要启动命令才能驱动电调，0x55 不需要启动命令就能驱动电调，0xAA 驱动电调

**之前必须发生启动命令**

默认情况下为不需要启动命令就可驱动电调

3：应答中 Reserve 位用来区分是电调应答还是广播帧指令

## 第 16 页

##### 4.4.6. MSG1(20050)

**MSG1 数据上报格式**

| CAN frame | RPM_L | RPM_H | PWM_L | PWM_H | Status_L | Status_H | Tail byte |
| --- | --- | --- | --- | --- | --- | --- | --- |
| 29bit message frame | payload[0] | payload[1] | payload[2] | payload[3] | payload[4] | payload[5] | payload[6] |

**数据帧参数解释**

| 参数 | 数据类型 | 描述 |
| --- | --- | --- |
| RPM | uint16 | 转速 |
| PWM | uint16 | 0-8191 |
| Status | uint16 | 电调运行实时状态 |

**Status 位域解释**

```text
                                                      Status
      Bit15            Bit14         Bit13          Bit12        Bit11          Bit10       Bit9          Bit8
                      方向标志          通信异常
   油门信号源
                        位          0：通信正
   0:CAN 油门
                       0：CW           常           运放异常         电机断线         MOS 短路        MOS 开路         堵转
   1:PWM 油门
                      1：CCW        1：通信异
                                      常
       Bit7             Bit6         Bit5           Bit4         Bit3           Bit2        Bit1          Bit0
                                                               定位完成
                                                               0：定位中
                                                                或定位失
                                                                  败
                                   油门未归
    电容过温              MOS 过温                      油门丢失         1：定位成            过流          欠压            过压
                                     零
                                                               功
                                                                （无锁桨
                                                                功能该位
                                                                 预留）
```

**灯色故障码：**

ABC 运放异常,灯色正常报故障，故障码，统一显示为运放故障。

## 第 17 页

**说明：**

1：MSG1 数据是 ESC 主动上报给主节点的数据。

2：默认上报率速为 10Hz，有效数据长度为 6Byte。MSG1/MSG2/MSG3（100ms）

3：用户根据具体使用需求通过 Set/Get Freq 调整主动上报速率( 实际最快 50ms)。

4：MOS 过温：MOS 温度大于 110?度该位为：1，否则为 0

电容过温： 电容温度大于 110?度该位为：1，否则为 0

5：过流：不同系列电调，过流阈值不一，具体请咨询售后技术支持

6：堵转：低速大电流触发阀值则报堵转

7： 欠压：上电后检测输入电源电压小于正常运行电压 该位为：1，否则为 0

过压：上电后检测输入电源电压大于正常运行电压 该位为：1，否则为 0

（注：欠压，过压只在上电过程中自检，电调正常运行中不检测）

**8、油门丢失：持续没有检测到有效油门信号**

油门未归零： 油门大于电调启动点油门；

9：电机断相，电机和电调线束连接异常，则该位会更新为：1，正常则为：0

10：短路：自检 MOS 桥短路该位为 1，正常为 0（注：MOS 桥短路只在上电过程中自检）

11：方向标志位：电调上电会将保存的电机转向上报，请确保三相电机接线和该方向标志位一致，因三相电机

接线会改变电机转向 0：CW 顺时针 1：CCW 逆时针

12：通信异常 0：表示 CAN-MCU 与 TI-MCU 通信正常;1：表示 CAN-MCU 与 TI-MCU 通信异常连续 2 秒内，未收到 TI-MCU 数据，则认为通信异常，在通信异常状态下，若收到数据并且数据正确，则恢复通信，清除该标志位

##### 4.4.7. MSG2(20051)

**MSG2 数据上报格式**

| CAN frame | Voltage_L | Voltage_H | Current_L | Current_H | Temperature | Tail byte |
| --- | --- | --- | --- | --- | --- | --- |
| 29bit message frame | payload[0] | payload[1] | payload[2] | payload[3] | payload[4] | payload[5] |

**数据帧参数解释**

| 参数 | 数据类型 | 描述 |
| --- | --- | --- |
| Voltage | uint16 | 电调输入电压（单位：V） (实际电压=Voltage/10) |
| Current | uint16 | 母线电流（单位：A）(实际电流=Current/10) |
| Temperature | uint8 | 温度（单位：℃） |

**说明：**

1：MSG2 数据是 ESC 主动上报给主节点的数据。

2：默认上报率为 10Hz，有效数据长度为 5Byte。

3：用户根据具体使用需求通过 Set/Get Freq 调整主动上报速率。

## 第 18 页

##### 4.4.8. MSG3(20052)

**MSG3 数据上报格式**

| CAN frame | MOS_T | CAP_T | Motor_T | Reserved | Reserved | Reserved | Reserved | Tail byte |
| --- | --- | --- | --- | --- | --- | --- | --- | --- |
| 29bit message frame | payload[0] | payload[1] | payload[2] | payload[3] | payload[4] | payload[5] | payload[6] | payload[7] |

**数据帧参数解释**

| 参数 | 数据类型 | 描述 |
| --- | --- | --- |
| MOS_T | uint8 | 电调 MOS 温度（单位：℃） |
| CAP_T | uint8 | 电调电容温度（单位：℃） |
| Motor_T | uint8 | 电机温度（单位：℃） |

**说明：**

1：MSG3 数据是 ESC 主动上报给主节点的附加数据。

2：默认该数据帧 10HZ 自动上报，用户根据需要可重新设定。

3：MOS_T 电调 MOS 温度仅对具有 MOS 温度检测的电调有效。

4：CAP_T 电调电容温度仅对具有电容温度检测的电调有效。

5：Motor_T 电调电机温度仅对具有电机温度检测的电调有效。

**（如没有电机温度检测，则默认发 0 度）**

6：用户根据具体使用需求通过 Set/Get Freq 调整主动上报速率。

##### 4.4.9. RawCommand(20100)

RawCommand 发送帧（四轴单帧，14*4=56bit=7Byte 有效字节）

| CAN frame | Throttle Data[0-6] | Tail byte |
| --- | --- | --- |
| 29bit message frame | Payload[0-6] | Payload[7] |

RawCommand 发送帧（八轴多帧，14*8=112bit=14Byte 有效字节）

**First frame:**

| CAN frame | CRC_L | CRC_H | Throttle Data[0-4] | Tail byte |
| --- | --- | --- | --- | --- |
| 29bit message frame | Payload[0] | Payload[1] | Payload[2-6] | Payload[7] |

**Middle frame:**

| CAN frame | Throttle Data[5-11] | Tail byte |
| --- | --- | --- |
| 29bit message frame | Payload[0-6] | Payload[7] |

**Last frame:**

| CAN frame | Throttle Data[12-13] | Tail byte |
| --- | --- | --- |
| 29bit message frame | Payload[0-1] | Payload[2] |

**数据帧参数解释**

| 参数 | 数据类型 | 描述 |
| --- | --- | --- |
| CRC | uint16 | Multi frame 中带数据签名的 CRC 校验结果 |
| Throttle Data | 7/14Byte | 数字油门数值，具体数据格式见说明 |

**说明：**

## 第 19 页

1：RawCommand 发送油门的命令，为广播帧不需要应答，总线上所有 ESC 同时接收解析。

2：每个油门通道占用 14bit，最高位 bit13 为符号位，数字油门范围为-8191~8191，0 表示 0 油门，8191 表示满油门，协议暂不支持负数字油门，给定负值判断为油门异常，状态位会返回油门异常，错误油门未达到超时时间则保持上次正常油门，超时则油门会自动归零。

3：用户根据实际电调数目情况选择使用四轴或八轴 RawCommand 数据帧。

4：RawCommand 数据发送格式解析（以四轴为例）：

a：假设我们需要向四个通道发送数值为 1000(0x03E8)的数字油门

待发数据(HEX)：{3E8, 3E8, 3E8, 3E8}

内存格式(HEX)：[E8, 03, E8, 03, E8, 03, E8, 03]

内存格式(BIN)：[11101000, 00000011, 11101000, 00000011, 11101000, 00000011, 11101000, 00000011]

b：油门发送时将原 16Bit 转换为 14Bit 的油门数据(去掉原 16bit 数据最高 2bit)

原 16Bit 数据：

```text
         HEX：[      0xE8        0x03     0xE8       0x03   0xE8       0x03        0xE8       0x03 ]
```

BIN：[1110_1000_0000_0011_1110_1000_0000_0011_1110_1000_0000_0011_1110_1000_0000_0011]转换为 14Bit 数据(去掉原数据高字节最高 2bit，如红色标记部分)：

HEX：[1110_1000_0000_1111_1010_0000_0011_1110_1000_0000_1111_1010_0000_0011]

```text
         BIN：[     0xE8         0x0F     0xA0       0x3E  0x80      0xFA        0x03   ]
```

发送数字油门数据：

Throttle Data[0-6]={ 0xE8，0x0F，0xA0，0x3E，0x80，0xFA，0x03}

c：八轴数据格式与四轴数据格式转换方式一致，需添加数据签名校验。

5：CAN 数字油门与 PWM 油门映射关系如下。CAN 油门周期 2.5ms 400HZ PWM 油门频率 50-500HZ

植保： 油门脉宽范围为 1050-1950us

行业： 油门脉宽范围为 1100-1940us

a：油门数据用 14bit 表示 -1 ~1 的区间（-8191~+8191）（分辨率为 1/ 16384）0 代表 0 油门， 1 代表顺时针最大油门。-1 逆时针最大油门，目前 ESC 支持 PWM 与 CAN 两种油门控制方式。对于传统 PWM 油门，固化油门为 1100us~1940us 的脉宽(可辨识油门脉宽范围为 800-2200us)    ，对于 CAN 数字油门，目前暂不支持负油门（负数字油门将会反馈油门异常）。

b：电调内部将 0~8191 的数字油门映射到 1100us~1940us 的 PWM 油门，再去控制电机转动，设置为 CAN油门方式下，原 PWM 输入口会产生数字油门对应的 PWM 脉宽。

##### 4.4.10. MSG Accel(20150) 

**MSG Accel 数据上报格式**

| CAN frame | Accel_X_L | Accel_X_H | Accel_Y_L | Accel_Y_H | Accel_Z_L | Accel_Z_H | Tail byte |
| --- | --- | --- | --- | --- | --- | --- | --- |
| 29bit message frame | payload[0] | payload[1] | payload[2] | payload[3] | payload[4] | payload[5] | payload[6] |

**数据帧参数解释**

| 参数 | 数据类型 | 描述 |
| --- | --- | --- |
| Accel_X | int16 | 加速度计 X 轴数据 |
| Accel_Y | int16 | 加速度计 Y 轴数据 |
| Accel_Z | int16 | 加速度计 Z 轴数据 |

## 第 20 页

**说明：**

1：MSG Accel 是 ESC 主动上报给主节点的数据，仅对配有六轴传感器的 ESC 有效。

2：输出数据为加速度计传感器原始数据。

##### 4.4.11. MSG Gyro(20151) （预留）

**MSG Gyro 数据上报格式**

| CAN frame | Gyro_X_L | Gyro_X_H | Gyro_Y_L | Gyro_Y_H | Gyro_Z_L | Gyro_Z_H | Tail byte |
| --- | --- | --- | --- | --- | --- | --- | --- |
| 29bit message frame | payload[0] | payload[1] | payload[2] | payload[3] | payload[4] | payload[5] | payload[6] |

**数据帧参数解释**

| 参数 | 数据类型 | 描述 |
| --- | --- | --- |
| Gyro_X | int16 | 陀螺仪 X 轴数据 |
| Gyro_Y | int16 | 陀螺仪 Y 轴数据 |
| Gyro_Z | int16 | 陀螺仪 Z 轴数据 |

**说明：**

1：MSG Gyro 是 ESC 主动上报给主节点的数据，仅对配有六轴传感器的 ESC 有效。

2：输出数据为陀螺仪传感器原始数据。

##### 4.4.12. BrushEsc MSG 1(20200) // 没用

**MSG BrushEsc 数据上报格式**

| CAN frame | Status | PWM_L | PWM_H | RPM_L | RPM_H | Tail byte |
| --- | --- | --- | --- | --- | --- | --- |
| 29bit message frame | payload[0] | payload[1] | payload[2] | payload[3] | payload[4] | payload[5] |

**数据帧参数解释**

| 参数 | 数据类型 | 描述 |
| --- | --- | --- |
| Status | uint8 | 有刷电调运行实时状态 |
| PWM | uint16 | 当前输出油门(0%-100%)=PWM/32768 |
| RPM | uint16 | 电调运行实时状态 |

**Status 位域解释**

```text
                                                           Status
     Bit7             Bit6            Bit5          Bit4            Bit3          Bit2          Bit1         Bit0
```

**油门方式**

```text
0：CAN 油门                                                                                       过流          油门异常
```

1：PWM 油门

**说明：**

1：MSG BrushEsc 是有刷电调节点自动上报数据实时数据的数据帧。

2：此数据帧仅在电调集成有刷并且开启了有刷功能以及数据上报后才会主动上报数据。

## 第 21 页

##### 4.4.13. RawCommandB(20250)

RawCommand2 发送帧（四轴单帧，14*4=56bit=7Byte 有效字节）

| CAN frame | Throttle Data[0-6] | Tail byte |
| --- | --- | --- |
| 29bit message frame | Payload[0-6] | Payload[7] |

RawCommand2 发送帧（八轴多帧，14*8=112bit=14Byte 有效字节）

**First frame:**

| CAN frame | CRC_L | CRC_H | Throttle Data[0-4] | Tail byte |
| --- | --- | --- | --- | --- |
| 29bit message frame | Payload[0] | Payload[1] | Payload[2-6] | Payload[7] |

**Middle frame:**

| CAN frame | Throttle Data[5-11] | Tail byte |
| --- | --- | --- |
| 29bit message frame | Payload[0-6] | Payload[7] |

**Last frame:**

| CAN frame | Throttle Data[12-13] | Tail byte |
| --- | --- | --- |
| 29bit message frame | Payload[0-1] | Payload[2] |

**数据帧参数解释**

| 参数 | 数据类型 | 描述 |
| --- | --- | --- |
| CRC | uint16 | Multi frame 中带数据签名的 CRC 校验结果 |
| Throttle Data | 7/14Byte | 数字油门数值，具体数据格式见说明 |

**说明：**

1：RawCommand2 是飞控(FMU)发送有刷电调油门的命令，广播帧不需要应答，总线上所有 ESC 同时接收解析。

2：每个油门通道占用 14bit，最高位 bit13 为符号位，数字油门范围为-8191~8191，0 表示 0 油门，8191 表示满油门，协议暂不支持负数字油门。

3：用户根据实际电调数目情况选择使用四轴或八轴 RawCommand2 数据帧。

4：数据发送格式与 RawCommand 一致。

##### 4.4.14. DLK MSG1 (20800) (没用)

**DLK MSG1 数据上报格式**

| CAN frame | RPM_L | RPM_H | PWM_In | PWM_Out | Status_L | Status_H | Reserved | Tail byte |
| --- | --- | --- | --- | --- | --- | --- | --- | --- |
| 29bit message frame | Payload[0] | Payload[1] | Payload[2] | Payload[3] | Payload[4] | Payload[5] | Payload[6] | Payload[7] |

**数据帧参数解释**

| 参数 | 数据类型 | 描述 |
| --- | --- | --- |
| RPM | uint16 | 转速 |
| PWM_In | uint8 | 输入油门(数值 0~100 表示 0%-100%) |
| PWM_Out | uint8 | 实际油门(数值 0~100 表示 0%-100%) |
| Status | uint16 | 电调运行实时状态 |

**Status 位域解释**

Status

## 第 22 页

| Bit15 | Bit14 | Bit13 | Bit12 | Bit11 | Bit10 | Bit9 | Bit8 |
| --- | --- | --- | --- | --- | --- | --- | --- |
| 方向位 | C 相运放异常 | B 相运放异常 | A 相运放异常 | 电机断线 | 上桥短路 | 上桥开路 | 堵转 |
| Bit7 | Bit6 | Bit5 | Bit4 | Bit3 | Bit2 | Bit1 | Bit0 |
| 电容过温 | MOS 过温 | 油门未归零 | 油门丢失 | -- | 过流 | 欠压 | 过压 |

**串口通道与格式化发送 CAN ID 对应关系**

| DATALINK 串口通道 | DATALINK CAN ID |
| --- | --- |
| 通道 1 | 0x01 |
| 通道 2 | 0x02 |
| 通道 3 | 0x03 |
| 通道 4 | 0x04 |
| 通道 5 | 0x05 |
| 通道 6 | 0x06 |
| 通道 7 | 0x07 |
| 通道 8 | 0x08 |

**说明：**

1：DLK MSG1 数据是 DATALINK 转发的数据帧(DATALINK 将串口协议电调数据转换为 CAN 数据帧)。

2：上报率速固定为 20Hz，有效数据长度为 7Byte。

3：CAN 总线速率固定为 1MHZ。

##### 4.4.15. DLK MSG2(20801)

**DLK MSG1 数据上报格式**

| CAN frame | Voltage_L | Voltage_H | Current_L | Current_H | Temp_1 | Temp_2 | Reserved | Tail byte |
| --- | --- | --- | --- | --- | --- | --- | --- | --- |
| 29bit message frame | Payload[0] | Payload[1] | Payload[2] | Payload[3] | Payload[4] | Payload[5] | Payload[6] | Payload[7] |

**数据帧参数解释**

| 参数 | 数据类型 | 描述 |
| --- | --- | --- |
| Voltage | float16 | 电调输入电压（单位：V） |
| Current | float16 | 母线电流（单位：A |
| Temp_1 | uint8 | MOS 温度（单位：℃） |
| Temp_2 | uint8 | 电容温度（单位：℃） |

**说明：**

1：DLK MSG1 数据是 DATALINK 转发的数据帧(DATALINK 将串口协议电调数据转换为 CAN 数据帧)。

2：上报率速固定为 20Hz，有效数据长度为 7Byte。

3：CAN 总线速率固定为 1MHZ。

##### 4.4.16. Set Id(210)

**Set ID 发送帧**

| CAN frame | ESC node id | Throttle channel | Tail byte |
| --- | --- | --- | --- |
| 29bit service frame | payload[0] | payload[1] | payload[2] |

## 第 23 页

**Set ID 应答帧**

| CAN frame | ESC node id | Throttle channel | Tail byte |
| --- | --- | --- | --- |
| 29bit service frame | payload[0] | payload[1] | payload[2] |

**数据帧参数解释**

| 参数 | 数据类型 | 描述 |
| --- | --- | --- |
| ESC node id | uint8 | 设置 CAN 总线连接电调的 node id（1~0x7D） |
| Throttle channel | uint8 | 选择当前 node id 所使用的数字油门通道 |

**说明：**

1：Set Id 是给 ESC 节点设置 ID 的命令，每个 ESC 对应一个 ID。

2：利用此命令设置电调 ID 时，总线上同时只能存在一个电调，若连接多个时将被统一设为同一 ID（广播帧）。

3：发送 Set ID 帧时，由于不明确待设置电调的 ID，为避免 Destination Node Id 轮询设置，设置 ID 命令为伪广播帧，设置时 Destination Node Id 将会被忽略，可以为任意值（0~0x7F）。

4：默认 ID 为 0x7D，ID 设置为 0x7D 时，不会主动上报数据，不为 0x7D，则上电自动上报数据。

5：ESC node id 设置范围为 1~0x7D(0、0x7E、0x7F 为保留 ID，禁用)。

6：Throttle channel 目前协议最大支持 8 个通道，该参数表示当前节点 ESC 使用 Raw Command 中哪一个油门通道（数字油门命令 Raw Command 为广播帧，发送 4/8 通道油门数据时 CAN 总线所有节点都可以接收到，节点 ESC 收到数据后根据设定的 Throttle channel 值来选择需要油门值），如：Throttle channel=0x01，则表示当前节点 ESC 使用 Raw Command 通道 1 油门值。

7：该参数设置后会保存 FLASH 内，掉电不丢失，可以重复设置。

##### 4.4.17. Set Baud(211)

**Set Baud 发送帧**

| CAN frame | Baud | Tail byte |
| --- | --- | --- |
| 29bit service frame | payload[0] | payload[1] |

**Set Baud 应答帧**

| CAN frame | Baud | Tail byte |
| --- | --- | --- |
| 29bit service frame | payload[0] | payload[1] |

**数据帧参数解释**

```text
       参数              数据类型                                           描述
                                                                       参数                   描述
                                                                            0              1Mbps
                                                                            1          500kbps(default)
       Baud             uint8            CAN 总线速率设置                         2              250kbps
                                                                            3              200kbps
                                                                            4              100kbps
                                                                            5              50kbps
```

**说明：**

## 第 24 页

1：设置 CAN 总线速率，设置后重新上电生效。

2：默认总线速率 500KHz，其它速率详见参数表。

3：该参数设置后会保存 FLASH 内，掉电不丢失，可以重复设置。

4.4.18. Set Led(212) （程序默认白灯，通过拨码开关设定灯色，好盈标准出货，拨码开关设置为绿色）

**Set Led 发送帧**

| CAN frame | Option | Color | Blink | Tail byte |
| --- | --- | --- | --- | --- |
| 29bit service frame | Payload[0] | payload[1] | payload[2] | payload[3] |

**Set Led 应答帧**

| CAN frame | Option | Color | Blink | Tail byte |
| --- | --- | --- | --- | --- |
| 29bit service frame | Payload[0] | payload[1] | payload[2] | payload[3] |

**数据帧参数解释**

```text
       参数              数据类型                                             描述
      Option            uint8       选项位，0：不保存，1：保存
                                                    R       G     B                  描述
                                                    0       0     0       全部熄灭
                                    RGB LED 灯颜色
                                                    0       0     1       蓝色 led 灯亮，其他灭
                                    Color 的低三 bit
                                                    0       1     0       绿色 led 灯亮，其他灭（default）
                                        有效。
       Color            uint8                       0       1     1       蓝色+绿色 LED 灯亮，其他灭
                                       bit[2]：R
                                                    1       0     0       红色 Led 灯亮，其他灭
                                       bit[1]：G
                                                    1       0     1       红色+蓝色 Led 灯亮，其他灭
                                       bit[0]：B
                                                    1       1     0       红色+绿色 led 灯亮，其他灭
                                                    1       1     1       红色+绿色+蓝色 led 灯亮，其他灭
                                                          参数                         描述
                                                          0x00            不闪烁（default）
                                                           0x01           1Hz 闪烁
       Blink            uint8         闪烁控制
                                                           0x02           2Hz 闪烁
                                                           0x05           5Hz 闪烁
                                                          其他              不执行操作，不闪烁。
```

**说明：**

1：Set Led Color 是主节点发送给 ESC 设置 Led 灯颜色的命令。

2：Option 为保存，ESC 收到后将 Color 与 Blink 设置为默认灯色并且保存，立即更新灯色；Option 为不保存，ESC 收到后立即更新灯色但不保存当前设置参数，掉电恢复原设置。

3：Color 为需要设置的颜色，低 3Bit 有效，对应 RGB 灯色，默认绿灯，详见参数解释 Color。

4：Blink 为闪烁控制，默认不闪烁，详见参数解释 Blink。

5：该参数保存 FLASH 内，掉电不丢失，可以重复设置。

6：此命令需要在数据上报恢复（MSG Control 命令）情况下，才能设置，数据暂停时，不能设置

注：1.若 ESC 有故障，RGB 轮流亮，即闪红灯 500ms 绿灯 500ms 黄灯 500ms 轮流。

## 第 25 页

##### 4.4.19. Set Rotation(213) （转向不可设置）

**Set Rotation 发送帧**

| CAN frame | Rotation | Tail byte |
| --- | --- | --- |
| 29bit service frame | payload[0] | payload[1] |

**Set Rotation 应答帧**

| CAN frame | Rotation | Tail byte |
| --- | --- | --- |
| 29bit service frame | payload[0] | payload[1] |

**数据帧参数解释**

```text
       参数              数据类型                                              描述
                                                                          参数                     描述
                                                                          0x00         顺时针（default）
     Rotation          uint8              ESC 电机旋转方向设置
                                                                          0x01         逆时针
                                                                          0xFF         查询当前电机的旋转方向
```

**说明：**

1：Set Rotation 是主节点发送给 ESC 设置电机旋转方向（顺时针/逆时针）的命令。

2：该命令只有在电机正常 0 油门时可正常设置。

3：默认顺时针，设置参数命令详见参数解释。

4：该参数设置后会保存 FLASH 内，掉电不丢失，可以重复设置。

5：该命令在数据上报关闭情况下，电机不会立即生效，需要在数据上报开关打开情况下才会立即生效即当数据上报关闭情况下，发送设置转向命令，然后转动电机，转向还是与之前一样，打开数据上报开后，转向才更新为设置时的转向一致

6：此命令在数据上报开启时，并且电机停转情况下才能设置，数据上报关闭和电机正在转动时均不能设置

##### 4.4.20. Set/Get Freq(214)

**Set/Get Freq 发送帧**

| CAN frame | Option | MSG_ID_L | MSG_ID_H | Frequency | Tail byte |
| --- | --- | --- | --- | --- | --- |
| 29bit service frame | payload[0] | payload[1] | payload[2] | payload[3] | payload[4] |

**Set/Get Freq 应答帧**

| CAN frame | Option | MSG_ID_L | MSG_ID_H | Frequency | Tail byte |
| --- | --- | --- | --- | --- | --- |
| 29bit service frame | payload[0] | payload[1] | payload[2] | payload[3] | payload[4] |

**数据帧参数解释**

```text
       参数              数据类型                                              描述
      Option           uint8        选项位，0：读取，1：写入
     MSG_ID            uint16       MSG 类型，MSG1，MSG2 对于数据类型 ID
                                           数据帧主动上报速率                          参数                 频率(Hz)
    Frequency          uint8
                                          MSG1 默认参数 5，50Hz                       1                  500
```

## 第 26 页

```text
                                          MSG2 默认参数 7，10Hz                   2            250
                                                                             3            200
                                   MSG1/MSG2/MSG3:默认参数 7，                    4            100
                                             10Hz                            5             50
                                                                             6             20
                                                                             7             10
                                                                             8             1
                                                                             9           0(不上报)
```

**说明：**

1：Set Freq 是主节点发送给 ESC 设置数据上报频率的命令。

2：Option 为读取时，ESC 忽略发送帧中 Frequency 数值，应答帧中 Frequency 为 ESC 当前设定参数。

3：Option 为写入时，Frequency 不合法则设置无效，返回 ESC 当前设定值；否则，参数覆盖 ESC 原设定值。

4：该参数设置后会保存 FLASH 内，掉电不丢失，可以重复设置。

##### 4.4.21. Throttle Select(215)

**Throttle select 发送帧**

| CAN frame | Throttle src | Tail byte |
| --- | --- | --- |
| 29bit service frame | payload[0] | payload[1] |

**Throttle select 应答帧**

| CAN frame | Throttle src | Tail byte |
| --- | --- | --- |
| 29bit service frame | payload[0] | payload[1] |

**数据帧参数解释**

```text
       参数              数据类型                                             描述
                                                                参数                  描述
    Throttle src       uint8              油门方式选择                0                CAN 数字油门
                                                                1            PWM 脉宽油门（default）
```

**说明：**

1：Throttle Select 是飞控 FMU 发送选择油门信号源的命令，支持 PWM 脉宽油门与 CAN 数字油门。

2：默认 PWM 脉宽油门，设置参数详见参数解释。

3：设置该命令请在零油门下设置。

4：该参数设置后会保存 FLASH 内，掉电不丢失，可以重复设置。

5：油门控制方式设置为 CAN 油门时，油门映射关系如下。

a：油门数据用 14bit 表示 -1 ~1 的区间（-8191~+8191）（分辨率为 1/ 16384）0 代表 0 油门， 1 代表顺时针最大油门。-1 逆时针最大油门，目前 ESC 支持 PWM 与 CAN 两种油门控制方式。对于传统 PWM 油门，固化油门为 1100us~1940us 的脉宽(可辨识油门脉宽范围为 800-2200us)，对于 CAN 数字油门，目前暂不支持负油门（负数字油门将会反馈油门异常）。

b：电调内部将 0~8191 的数字油门映射到 1100us~1940us 的 PWM 油门，再去控制电机转动，设置为 CAN油门方式下，原 PWM 输入口会产生数字油门对应的 PWM 脉宽。

6：运行 PWM 模拟油门与 CAN 数字油门同时输入，但两者油门值要一致。

## 第 27 页

##### 4.4.22. Self Test(216)

**Self Test 发送帧**

| CAN frame | Tail byte |
| --- | --- |
| 29bit service frame | payload[0] |

**Self Test 应答帧**

| CAN frame | Status | Tail byte |
| --- | --- | --- |
| 29bit service frame | payload[0] | payload[1] |

**数据帧参数解释**

```text
       参数              数据类型                                                   描述
                                                                           参数                                 描述
      Status             uint8                   自检状态                          0                          自检通过
                                                                               1                          自检失败
```

**说明：**

1：Self Test 是查询电调自检状态的命令。//（HW318 里面要确认是否处理正确）；

##### 4.4.23. Set Angle(217)

**Set Angle 发送帧**

| CAN frame | Option | Angle_L | Angle_H | Tail byte |
| --- | --- | --- | --- | --- |
| 29bit service frame | Payload[0] | Payload[1] | Payload[2] | payload[3] |

Set Angle 应答帧(Option=0,1,,2,3)

| CAN frame | Option | Angle_L | Angle_H | Tail byte |
| --- | --- | --- | --- | --- |
| 29bit service frame | Payload[0] | Payload[1] | Payload[2] | payload[3] |

**Set Angle 应答帧(Option=4)**

| CAN frame | Option | SetAngle_L | SetAngle_H | RealAngle_L | RealAngle_H | Tail byte |
| --- | --- | --- | --- | --- | --- | --- |
| 29bit service frame | Payload[0] | Payload[1] | Payload[2] | payload[3] | payload[4] | payload[5] |

**数据帧参数解释**

```text
       参数              数据类型                                                   描述
                                                     读取 ESC 设定的                     发送                  Angle 为任意值
                                          0x00
                                                      定位角度                          应答                Angle 为设定角度值
                                                     写入 ESC 设定的                     发送                Angle 为设定角度值
      Option             uint8            0x01
                                                      定位角度                          应答                Angle 为设定角度值
                                                                              Angle=0x0000               关闭定位功能
                                          0x02        角度定位使能
                                                                              Angle=0x0001               开启定位功能
```

## 第 28 页

```text
                                                                                发送          Angle 为任意值
                                         0x03            定位角度校准
                                                                                应答          Angle 为校准值
                                                                                发送          Angle 为任意值
                                         0x04          读取当前电机角度                           SetAngle 为设定角度
                                                                                应答
                                                                                          RealAngle 为实际角度
```

**说明：**

1：Set Angle 是主节点设置 ESC 桨叶定位角度的命令，ESC 停止运行时桨叶会停止在设置的角度位置。

2：该参数设置后会保存 FLASH 内，掉电不丢失，可以重复设置。

3：该参数仅对支持停转定位的电调。

4：角度设置范围为 0x0000~0xFFFF(0°~360°)

5：此命令在数据上报开启时才能设置，数据上报关闭时不能设置

##### 4.4.24. Accel-Gyro Configuration(218) （预留）

Accel-Gyro Configuration 发送帧

| CAN frame | AccelConf | GyroConf | Tail byte |
| --- | --- | --- | --- |
| 29bit service frame | Payload[0-2] | Payload[3~5] | Payload[6] |

Accel-Gyro Configuration 应答帧

| CAN frame | AccelConf | GyroConf | Tail byte |
| --- | --- | --- | --- |
| 29bit service frame | Payload[0-2] | Payload[3~5] | Payload[6] |

**数据帧参数解释**

数据

```text
参数                                                                 描述
        类型
                                                              0     读取加速度计配置参数
                               bit[7]           OPTION
                                                              1     写入加速度计配置参数
                                                                                     参数    (g)     (LSB/g)
                                                                                     0     ±4       8192
                              bit[6:5]          FS_SEL       加速度计量程设定                1     ±8       4096
                 Payload[0]
                                                                                     2    ±16       2048
```

**Accel**

```text
        uint24                                                                       3    ±32       1024
```

**Conf**

```text
                               bit[4]             --        保留
                               bit[3]      FCHOICE_B        加速度计滤波器选择，，详情见芯片手册
                              bit[2:0]      DLPF_CFG        加速度计滤波器配置，详情见芯片手册
                 Payload[1]   bit[7:0]     SMPLRT_DIV       加速度计采样频率分频系数，详情见芯片手册
                                                            0x00    加速度计数据禁止输出
                 Payload[2]   bit[7:0]    OUTPUT_RATE
                                                            其它      加速度计数据上报周期（单位：ms）
                                                              0     读取陀螺仪配置参数
                               bit[7]           OPTION
                                                              1     写入陀螺仪配置参数
```

**Gyro**

```text
        uint24   Payload[0]                                                          参数   (dps)   (LSB/dps)
```

**Conf**

```text
                              bit[6:5]          FS_SEL        陀螺仪量程设定                0    ±500      65.5
                                                                                     1    ±1000     32.8
```

## 第 29 页

```text
                                                                                                  2      ±2000              16.4
                                                                                                  3      ±4000              8.2
                                  bit[4:3]      FCHOICE_B          陀螺仪滤波器选择，详情见芯片手册
                                  bit[2:0]      DLPF_CFG           陀螺仪滤波器配置，详情见芯片手册
                   Payload[1]     bit[7:0]     SMPLRT_DIV          陀螺仪采样频率分频系数，详情见芯片手册
                                                                   0x00      陀螺仪数据禁止输出
                   Payload[2]     bit[7:0]    OUTPUT_RATE
                                                                   其它        陀螺仪数据上报周期（单位：ms）
```

**说明：**

1：Accel-Gyro Configuration 是六轴加速度计陀螺仪传感器配置命令，仅对配有六轴传感器的 ESC 有效。

2：六轴传感器采样高精度传感器芯片 ICM-20601，详细参数见请查阅芯片手册。

3：数据上报速率 OUTPUT_RATE 默认为 0x00，禁止数据输出，配置数据上报速率时请根据总线情况进行配置以免造成总线阻塞。

4：SMPLRT_DIV 加速度计与陀螺仪相同，陀螺仪的 SMPLRT_DIV 采用加速度计的 SMPLRT_DIV 值。

5：加速度计陀螺仪默认配置参数，详细参数见请查阅芯片手册

```text
                配置项                                    加速度计                                              陀螺仪
                FS_SEL             3     量程±32g                                          3     量程±4000dps
            FCHOICE_B              0     低通滤波器时能                                         0     低通滤波器时能
                                              3-dB         Noise             Rate               3-dB          Noise          Rate
               DLPF_CFG            3         BW (Hz)      BW (Hz)            (kHz)       1     BW (Hz)       BW (Hz)         (kHz)
                                              44.8          61.5              1                  176          177              1
            SMPLRT_DIV             3     采样速率=1KHz/(1+3)=250Hz
           OUTPUT_RATE             0     数据禁止输出                                          0     数据禁止输出
4.4.25. Brush Esc Configuration(219)                 （预留）
```

Brush Esc Configuration 发送帧

| CAN frame | Option | Throttle type | Throttle channel | MSG Info | Tail byte |
| --- | --- | --- | --- | --- | --- |
| 29bit service frame | Payload[0] | Payload[1] | Payload[2] | Payload[3] | Payload[4] |

Brush Esc Configuration 应答帧

| CAN frame | Option | Throttle type | Throttle channel | MSG Info | Tail byte |
| --- | --- | --- | --- | --- | --- |
| 29bit service frame | Payload[0] | Payload[1] | Payload[2] | Payload[3] | Payload[4] |

**数据帧参数解释**

```text
       参数                       位域                                                       描述
                                                                                         0       禁用有刷电调
      Option              Payload[0]          有刷电调使能
                                                                                         1       启用有刷电调
                                                                                         0       CAN 数字油门
   Throttle type          Payload[1]          有刷电调输入油门选择
                                                                                         1       PWM 脉宽油门
 Throttle channel         Payload[2]          有刷电调数字油门通道(1,2,3...)
                                                                                     N=1~250     上报周期为 10*N(ms)
    MSG Info              Payload[3]          有刷电调数据信息
                                                                                      其它         禁止数据上报
```

## 第 30 页

**说明：**

1：Brush Esc Configuration 是主节点设置有刷电调配置参数的命令。

2：Throttle channel 在 Throttle type 设置为 CAN 数字油门时生效此时有刷 PWM 输入口禁用。

3：油门控制方式设置为 CAN 油门时，油门映射关系如下。

a：油门数据用 14bit 表示 -1 ~1 的区间（-8191~+8191）（分辨率为 1/ 16384）。

b：PWM 油门范围为 1100us~1940us 的脉宽(可辨识油门脉宽范围为 800-2200us)。

c：CAN 油门为 0~8191(与 1100us~1940us 脉宽油门对应，即数字 0 对应 1100us 脉宽油门，8191 对应 1940us脉宽油门)。

d：目前暂不支持负油门（负数字油门将会反馈油门异常）。

4：Brush Esc Configuration 是主节点设置有刷电调配置参数的命令。

5：该指令对有刷电调有效，默认启用有刷电调，PWM 油门，禁止数据上报。

##### 4.4.26. Ser Set Id(220)

**Ser Set ID 发送帧**

| CAN frame | ESC node id | Throttle channel | Tail byte |
| --- | --- | --- | --- |
| 29bit service frame | payload[0] | payload[1] | payload[2] |

**Ser Set ID 应答帧**

| CAN frame | ESC node id | Throttle channel | Tail byte |
| --- | --- | --- | --- |
| 29bit service frame | payload[0] | payload[1] | payload[2] |

**数据帧参数解释**

| 参数 | 数据类型 | 描述 |
| --- | --- | --- |
| ESC node id | uint8 | 设置 CAN 总线连接电调的 node id（1~0x7D） |
| Throttle channel | uint8 | 选择当前 node id 所使用的数字油门通道 |

**说明：**

1：Ser Set Id 是给 ESC 节点设置 ID 的命令，每个 ESC 对应一个 ID。

2：利用此命令设置电调 ID 时，总线上可以存在多个 ESC，但不能是相同的 ESC ID

3：发送 Ser Set ID 帧时，需要知道预设的 ESC ID 值

4：默认 ID 为 0x7D，ID 设置为 0x7D 时，不会主动上报数据，不为 0x7D，则上电自动上报数据。

5：ESC node id 设置范围为 1~0x7D(0、0x7E、0x7F 为保留 ID，禁用)。

6：Throttle channel 目前协议最大支持 8 个通道，该参数表示当前节点 ESC 使用 Raw Command 中哪一个油门通道（数字油门命令 Raw Command 为广播帧，发送 4/8 通道油门数据时 CAN 总线所有节点都可以接收到，节点 ESC 收到数据后根据设定的 Throttle channel 值来选择需要油门值），如：Throttle channel=0x01，则表示当前节点 ESC 使用 Raw Command 通道 1 油门值。

7：该参数设置后会保存 FLASH 内，掉电不丢失，可以重复设置。如该 ID 丢失，则会恢复到默认 ID 0x7d,此时，红灯闪烁 150ms，绿灯闪烁 150ms 轮流闪烁，提示参数有问题，已经恢复了全部的设置参数为默认值，此时 CAN油门输出禁止，PWM 油门可正常输出；必须要重新设置一次 ID、油门通道为正常值才能清除该异常，CAN 油门才

**能正常使用**

## 第 31 页

##### 4.4.27. ESC_Fault_Data(221)

1、此帧 ID 用于电调故障存储数据读取，数据内容沿用 HOBBYWING 电调通讯协议 B01.0.06 中的对应的 故障存储数据格式 的指令进行发送和解析。

##### 4.4.28. ESC Information(240)

**ESC Information 发送帧**

| Can frame | Option | Tail byte |
| --- | --- | --- |
| 29bit service frame | payload[0] | payload[1] |

**ESC Information 应答帧**

| CAN frame | CRC | Option | Information | Tail byte |
| --- | --- | --- | --- | --- |
| 29bit service frame | uint16 | uint8 | Array[56] | uint8 |

**数据帧参数解释**

```text
       参数              数据类型                                              描述
       CRC              uint16       multi-frame 中带数据签名的 CRC 校验结果，低字节在前高字节在后
      Option            uint8        获取电调的消息类型
                         uint8
                                     电调通讯程序软件版本
                       Array[16]
                         uint8
                                     电调通讯程序硬件版本
   Information         Array[16]
  (Option=0x00)          uint8
                                     电调通讯程序设备类型
                       Array[16]
                        uint8
                                     电调通讯程序软件唯一码
                       Array[8]
                         uint8
                                     电调驱动程序软件版本
                       Array[16]
                         uint8
                                     电调驱动程序硬件版本
   Information         Array[16]
  (Option=0x01)          uint8
                                     电调驱动程序设备类型
                       Array[16]
                        uint8
                                     电调驱动程序软件唯一码
                       Array[8]
                                     Array[0~11]                   硬件唯一码
                         uint8
                                     Array[12~13]                  Array[0~5]的 CRC16 校验
                       Array[16]
                                     Array[14~15]                  Array[6~11]的 CRC16 校验
```

Information uint8

```text
  (Option=0x02)                      电调使用的协议文件版本
                       Array[8]
                         uint8
                                     预留
                       Array[32]
```

**说明：**

## 第 32 页

1：ESC Information 是获取当前电调驱动程序信息的命令。

2：Information 信息只可读不可写。

3：按照多帧传输格式进行传输。

##### 4.4.29. Maintance Information(241)

**Maintance Info 发送帧**

| CAN frame | Option | Tail byte |
| --- | --- | --- |
| 29bit service frame | Payload[0] | payload[1] |

**Get Maintance Info 应答帧**

| CAN frame | Life cycle | Latest cycle | Tail byte |
| --- | --- | --- | --- |
| 29bit service frame | payload[0~3] | payload[4~6] | payload[7] |

**数据帧参数解释**

```text
       参数                 数据类型                                                         描述
                                                 0      获取保养信息，最近保养时间不清零
      Option                uint8
                                                 1      获取保养信息，并将最近的保养时间清零
     Life cycle             uint32        电机转动的总累计时间（单位：分）
    Latest cycle            uint24        最近保养后的工作时间（单位：分）
```

**说明：**

1：Maintance Info 是主节点获取当前电调保养信息的命令。

2：ESC 上电后，电机不一定转动，Life cycle 只统计电机转动的时间。

3：用户若对电极电调进行保养，可发射此帧将 Option 置 1 清零最近保养时间。

4.4.30. Get Major Configuration(242) （）

Get Major Configuration 发送帧

| CAN frame | Option | Tail byte |
| --- | --- | --- |
| 29bit service frame | Payload[0] | Payload[1] |

Get Major Configuration 应答帧

| CAN frame | Configuration | Tail byte |
| --- | --- | --- |
| 29bit service frame | Payload[0-6] | Payload[7] |

**数据帧参数解释**

```text
    参数                     位域                                                          描述
   Option               Payload[0]               电调类型编号，此编号不同，回应数据 Configuration 位域代表意义不同
                                 Bit[7]          电机旋转方向(0：顺时针，1：逆时针)
                   Payload[0]    Bit[6]          油门信号源(0：CAN 数字油门，1：PWM 油门)
```

**Configuration**

Bit[5:0] 设定的数字油门通道

**(Option=0)**

```text
                                Bit[7:3]         LED 闪烁状态
                   Payload[1]
                                Bit[2:0]         LED 静态灯色 RGB
```

## 第 33 页

```text
                    Bit[7:4]   MSG2 数据帧上报速率
       Payload[2]
                    Bit[3:0]   MSG1 数据帧上报速率
       Payload[3]   Bit[7:0]   定位角度数值低字节
       Payload[4]   Bit[7:0]   定位角度数值高字节
       Payload[5]   Bit[7:0]   保留
       Payload[6]   Bit[7:0]   保留
```

**说明：**

1：Get Major Configuration 是主节点快速获取电调主要参数配置信息的数据帧。

2：Option 表示电调类型。

## 第 34 页

### 5. 附件

#### 5.1. CRC support：

**CRC 算法描述:**

**Name: CRC-16-CCITT-FALSE**

Description: http://reveng.sourceforge.net/crc-catalogue/16.htm#crc.cat.crc-16-ccitt-false

**Initial value: 0xFFFF**

**Poly: 0x1021**

**Reverse: no**

**Output XOR: 0**

**Check: 0x29B1**

```c
/*
 * CRC functions
 */
uint16_t crcAddByte(uint16_t crc_val, uint8_t byte)
{
      crc_val ^= (uint16_t) ((uint16_t) (byte) << 8);
      for (int j = 0; j < 8; j++)
      {
          if (crc_val & 0x8000U)
          {
               crc_val = (uint16_t) ((uint16_t) (crc_val << 1) ^ 0x1021U);
          }
          else
          {
               crc_val = (uint16_t) (crc_val << 1);
          }
      }
      return crc_val;
}

uint16_t crcAddSignature(uint16_t crc_val, uint64_t data_type_signature)
{
      for (int shift_val = 0; shift_val < 64; shift_val += 8)
      {
          crc_val = crcAddByte(crc_val, (uint8_t) (data_type_signature >> shift_val));
      }
      return crc_val;
}
```


## 第 35 页

```c
uint16_t crcAdd(uint16_t crc_val, const uint8_t* bytes, size_t len)
{
     while (len--)
     {
         crc_val = crcAddByte(crc_val, *bytes++);
     }
     return crc_val;
}

5.2. float16 support：

/*
UAVCAN 浮点数据类型转换
*/
union FP32
{
     uint32_t u;
     float f;
};

const union FP32 f32inf = { 255UL << 23 };
const union FP32 f16inf = { 31UL << 23 };
const union FP32 magic    = { 15UL << 23 };
const uint32_t sign_mask = 0x80000000U;
const uint32_t round_mask = ~0xFFFU;

uint16_t ConvertFloatToFloat16(float value)
{
     uint16_t out = 0;
     union FP32 in;
     uint32_t sign = 0;
     in.f = value;
     sign = in.u & sign_mask;
     in.u ^= sign;

     if (in.u >= f32inf.u)
     {
         out = (in.u > f32inf.u) ? (uint16_t)0x7FFFU : (uint16_t)0x7C00U;
     }
     else
     {
         in.u &= round_mask;
```


## 第 36 页

```c
        in.f *= magic.f;
        in.u -= round_mask;
        if (in.u > f16inf.u)
        {
            in.u = f16inf.u;
        }
        out = (uint16_t)(in.u >> 13);
    }
    out |= (uint16_t)(sign >> 16);
    return out;
}

float ConvertFloat16ToFloat(u16 value)
{
    const union FP32 magic = { (254UL - 15UL) << 23 };
    const union FP32 was_inf_nan = { (127UL + 16UL) << 23 };
    union FP32 out;

    out.u = (value & 0x7FFFU) << 13;
    out.f *= magic.f;
    if (out.f >= was_inf_nan.f) {
        out.u |= 255UL << 23;
    }
    out.u |= (value & 0x8000UL) << 16;
    return out.f;
}
```
