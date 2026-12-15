> **本目录已按 .47 本机现状刷新（2026-11-23 15:52）**：`config/device.json` 是 .47 的实机配置（爬绳器 `/dev/ttyS9`、六路相机 3+3 拓扑 `fc400000.usb`），不是 .211 的台架配置。
> .47 的对齐过程、编译/重启命令与下机实测清单见 `/root/km3/47-对齐与实测说明.md`。

# 把这一套搬到另一块板子

本文件按 **2026-11-23 15:30** 的 `.211` 现场状态核对生成，对应 APK `km3-t04-rc-1123.apk`（md5 `2f4975a7ba5f5c67ffcea6ddbad5db25`）。
目标机要求同型号：`TL3588-EVM` / RK3588，内核 `6.1.141-rt36 PREEMPT_RT`（`km3-rt-controller` 带 `--require-realtime`，非 RT 内核直接拒绝启动）。

## 0. 这一版是什么

- 遥控链路已通：CH9/CH10 爬绳器 R1/R2、CH11 两路推进器（同步）、CH8 停止键。
- 本轮修的是设备端一处锁存：风机**失转锁存原先不会自动解除**，现场表现是"给一次油门能动，停下后第二次再也起不来"。改动只有 `x6_plus_driver.cpp` 的 `TryStandbyRelease()` 一个条件（两行），依据是 `x6_plus_config.hpp` 里 `kStandbyConfirmUs` 已写明的契约：普通停车与失转回零待命，只有急停与掉线必须显式复位。
- 三个产物、五个单元、配置与 udev 规则全部按现状取，md5 见 `MD5SUMS.txt`。

## 1. 换板子一定会变、必须先处理的 5 项

| 项 | 现在这块板子的值 | 新板子上要做什么 |
| --- | --- | --- |
| `/data` 分区 | `/dev/sda1`，fstab 写 `UUID=1b5ad216-e39b-418b-89a9-3a6ab5dfc467` | 换盘或重装后 UUID 必然变。`blkid /dev/sda1` 查新值替换 `/etc/fstab`，否则**三个服务全部因 `RequiresMountsFor=/data` 拒绝启动** |
| 无线地址 | `wlan0` = `192.168.0.211/23`（DHCP，SSID `致峰.`） | 新板子 MAC 不同，拿到的地址不同。**`.211` 不能照抄**，按新地址连 |
| 设备私钥 | `/etc/km3/keys/device.ed25519` | 不随包走。新板子自己生成，再登记到手台/服务器 |
| `direct_allowed_peers` | `device.json` 里 8 个地址，含手台的 `192.168.144.11` | 手台换段或换址后要把新地址加进这个数组，否则控制口一律拒绝 |
| `/opt/km3/current` | 软链 → `/opt/km3/releases/0.2.1-t04` | 复制 `/opt/km3` 必须保留软链（`rsync -a` / `cp -a`），别只拷目录树 |

`eth1` 的 `192.168.144.10/24` **必须保持**：控制口只听 `192.168.144.10:8888`（`device.json` 的 `network.listen_address`），手台也在这段。

另外两项容易被忽略、但缺了就动不了：

- `km3` 用户必须存在，且属 `dialout`、`video`、`render` 组（现板 uid 999）。三个服务都以它运行。
- `km3-bench-dhcp.service` 里写死了手台 MAC `c2:8c:86:5e:8c:c6` → `192.168.144.180`。手台没换就照用；换了手台要改这一行，或者干脆停掉这个台架专用单元。

## 2. 可移植集合（就是本目录）

| 路径 | 落到新板子 | 说明 |
| --- | --- | --- |
| `bin/km3-rt-controller`、`bin/km3-core`、`bin/km3-video` | `/opt/km3/releases/0.2.1-t04/` | 现运行的三个产物，与 `/root/km3/build/t04-release` 的构建产物**逐字节一致** |
| `bin/launch_process.py`、`bin/libpmp4010_velocity.so.1.0.0` | 同上 | `km3-core`/`km3-video` 由 python 启起来；`.so` 给抬降驱动用 |
| `config/device.json`、`can.env`、`authorized_users.json`、`l7p.conf` | `/etc/km3/` | 按现状快照。若新板子接线不同，先比对 `bus`、`instances`、`video.cameras` |
| `systemd/km3-*.service` + `km3-*.service.d/` | `/etc/systemd/system/` | 5 个单元 + 3 组 drop-in。**别漏 `km3-video.service.d/30-t04-restart.conf`**，图传掉线后没有它会一直起不来 |
| `udev/70-km3-serial.rules`、`udev/71-km3-uvc.rules` | `/etc/udev/rules.d/` | **漏了它 `/dev/ttyS3` 不归 `km3` 用户，爬绳器驱动开不了串口** |
| `apk/km3-t04-rc-1123.apk` | 装到手台 | 见第 4 节 |
| `src/android-src-1123.tar.gz` | 任意 | 与 APK 同源的手台源码（`android/app/src` 全量） |

设备端/服务器源码在 `/root/km3`（`device/`、`server/`、`admin-web/`、`common/`、`third_party/`、`tools/`），连同 `build/t04-release` 一起 `rsync` 过去即可在板子上直接重编。

## 3. 步骤

```bash
# 0) 先在新板子上把前置条件补齐
id km3 || useradd -r -u 999 -m -d /home/km3 -G dialout,video,render -s /bin/bash km3
mkdir -p /opt/km3/releases /data
#   /data 挂好并把 fstab 的 UUID 改成新盘的（见第 1 节），这条必须先成
findmnt /data

# 1) 源码树 + 构建目录（含 dist）
rsync -a 旧板:/root/km3/ /root/km3/

# 2) 配置
install -o root -g km3 -m 0640 /root/km3/dist/config/device.json \
        /root/km3/dist/config/authorized_users.json /etc/km3/
install -o km3  -g km3 -m 0640 /root/km3/dist/config/can.env /etc/km3/
install -o root -g root -m 0644 /root/km3/dist/config/l7p.conf /etc/km3/
mkdir -p /etc/km3/keys        # 私钥不拷，见第 1 节

# 3) 单元与 udev
cp /root/km3/dist/systemd/km3-*.service /etc/systemd/system/
cp -r /root/km3/dist/systemd/km3-*.service.d /etc/systemd/system/
cp /root/km3/dist/udev/*.rules /etc/udev/rules.d/
udevadm control --reload && udevadm trigger
systemctl daemon-reload
systemctl enable km3-can km3-core km3-rt-controller km3-video

# 4) 部署目录（保留软链）
rsync -a 旧板:/opt/km3/ /opt/km3/
ls -l /opt/km3/current          # 必须仍是指向 releases/0.2.1-t04 的软链
#    或者不用 rsync，直接把 dist/bin 铺进去：
#    mkdir -p /opt/km3/releases/0.2.1-t04 && cp -a /root/km3/dist/bin/. /opt/km3/releases/0.2.1-t04/
#    ln -sfn /opt/km3/releases/0.2.1-t04 /opt/km3/current

# 5) 起服务
systemctl start km3-can km3-core km3-rt-controller km3-video
```

网络：`eth1` 固定 `192.168.144.10/24`（NetworkManager 连接名 `Wired connection 2`，`method=manual`）。这块板子的 nmconnection 在 `backup-final-1123` 里留了档，也可用 `nmcli` 重建：

```bash
nmcli con add type ethernet ifname eth1 con-name "Wired connection 2" \
      ipv4.method manual ipv4.addresses 192.168.144.10/24
```

只重编某个目标时（**不要**不带 `--target`，8G 内存会 OOM，`cc1plus` 被杀后 sshd 会卡在横幅阶段）：

```bash
cmake --build /root/km3/build/t04-release --target km3-rt-controller -j 4
```

## 4. 装手台

```bash
adb install -r -d /root/km3/dist/apk/km3-t04-rc-1123.apk
```

装完在 App 里确认两处（换板子后不会自动跟着走）：

1. 图传地址：现在是 `192.168.144.10:8096`，设备号 `km3-test-001`。
2. 控制直连：板端听 `192.168.144.10:8888`，手台必须在这个网段（现场 `192.168.144.11`），且该地址要出现在 `direct_allowed_peers` 里。

## 5. 开机后按这五条核对

```bash
# 1) 四个服务 active（km3-can 是 oneshot，显示 active (exited) 是对的）
systemctl is-active km3-can km3-core km3-rt-controller km3-video
systemctl is-enabled km3-can km3-core km3-rt-controller km3-video

# 2) 控制口只绑图传网段
ss -ltnp | grep 8888

# 3) 串口权限归 km3（缺 udev 规则时这里是 root:dialout）
ls -l /dev/ttyS3

# 4) 总线真的在发帧：隔 3 秒看两次，TXF 必须递增（当前约 350~410 帧/秒）
cat /proc/net/can/stats

# 5) 实时循环没有越界
tail -3 /data/km3/logs/km3-rt-controller.log
```

> `candump can0` 看不到 RT 控制器发出的帧，这是**正常**的：`SocketCanDevice::Open()` 显式关掉了 `CAN_RAW_LOOPBACK`，目的是区分"发出去了"和"真上了总线"。判断发帧只能看 `/proc/net/can/stats` 的 TXF。

手台侧确认：

```bash
adb logcat -s Km3RcCmd     # 每 2 s 一条状态行，变化时才打
```

状态行应出现 `新鲜度=FRESH 爬绳目标=1 推进目标=2`：目标数为 0 说明设备没连上或该模块不可用。

## 6. 遥控通道对照

| 通道 | 功能 | 下发 |
| --- | --- | --- |
| CH6 | 毛刷三档 | 本版只解码显示 |
| CH7 | 六路图传开关 | 切画面 |
| CH8 | 停止键 | 爬绳器 + 推进器一起停 |
| CH9 / CH10 | 爬绳器上升 / 下降（R1 / R2） | `climb.set_velocity`，速度取 CH12 |
| CH11 | 推进器油门旋钮 | `thruster.set_output`，0~8000 步长 50（161 档），左右两路同一帧同值 |
| CH12 | 爬绳速度旋钮 | 500~3000 步长 50（51 档） |
| CH13~CH16 | 四路抬降摇杆 | `lift.set_position`（八路 `pending=true`，不会动） |

**手台上每个功能必须先在遥控器里分配好通道**，没分配的通道原始值恒为 `LOW_LEVEL=1200`（或 `KNOB_LOW=1050`），现场表现就是"这一路完全没反应"，而板端与 App 侧一切正常。R2 就踩过这个坑。

## 7. 换手台后命令被拒

手台签名密钥由手台自己的 keystore 生成（`no_backup/signing-policy.json`，模式 `DEVICE_BOUND_NO_ATTESTATION_V1`，绑本机 android_id 与 build 指纹），板端按 `key_id` 校验，不通过回 `EVerifyFailed`。`/etc/km3/authorized_users.json` 目前只登记了一个带 `estop.clear` 能力的 key，不是普通命令用的那把 —— 命令全被拒时先查这一层。

## 8. 不要拷的东西

- `/data/km3/logs/`：55 MB 历史日志 + 归档，新板子不需要。`/data/km3/state/` 里的 `estop.latch`、`replay.state` 也不该带过去（带走等于把急停锁存复制一份）。
- `/etc/km3/keys/device.ed25519`：板子身份，每块各自生成。
- `/root/km3/android/backup-*` 这类过程备份：本机已留档，板端不留。
