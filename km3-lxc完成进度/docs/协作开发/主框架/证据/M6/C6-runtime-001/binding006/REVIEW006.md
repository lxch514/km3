# C6-runtime-001：006精确绑定待审包

只做本地006绑定、默认入口与拒绝守卫验证；本轮没有SSH/ADB、远端读取或写入、RT/ldd/validator/服务操作。005/f121及原工具/packet原字节保留在父目录，其精确SHA见[preserved005-pins.json](preserved005-pins.json)。006新版本全部位于本目录，不覆盖005历史。

## 最终本地审查对象

| 文件 | SHA-256 |
| --- | --- |
| [prepare.py](prepare.py) | `20c707d3578b0b6da71c8739dfbf0ed8f5948d352c058187ac2364f9a07d1d92` |
| [board_backend.py](board_backend.py) | `907d69e7dfa91923214f0ad35039eca0736159f7053badd450cc1b440a21b689` |
| [board-plan.approved-baseline006.json](board-plan.approved-baseline006.json) | `5d8f10363cde22c91ba6175889be521ea77903c93a0b0cd9994c2f5ddd2f9345` |
| [incoming_remote.py](incoming_remote.py) | `fcac3370932391d197cb33fc474f979124bda03d4c76a4c6fd591991b8ce1f15` |
| [incoming_upload.py](incoming_upload.py) | `7edaca50fcb11562f3285a64b991fd491dce28bafe07320dc2d04f05489d5cfe` |
| [incoming-upload006.packet.json](incoming-upload006.packet.json) | `0d795072db8104d777c6adfaceeb7851f69f0a901ddacdec2e3e754e6bdbdc3b` |
| [incoming-upload006.plan.json](incoming-upload006.plan.json) | `fa93472bc99b440ec9bf2cf1cab2dfbe0949aaa88a9aad700d0051a3a65410f9` |
| [validate_bindings.py](validate_bindings.py) | `20e7ffbb6f7dc7e3dad80382a6f692afaee19a8e17989b1af363ef9f7cb0a9e0` |

精确stdin为1412964bytes，包含RT、006 backend、006 prepare、approved-baseline006 plan四个文件；远端各root:root0600，目标目录root:root0700。完整SSH argv模板和内嵌receiver源码在[incoming-upload006.plan.json](incoming-upload006.plan.json)，stdin精确字节在[packet](incoming-upload006.packet.json)。仅source绑定时生成的早期plan/packet另存`sourceonly006-001`/`sourceonly001`，未覆盖。

## 006来源及真实新main证据

- 冻结`/tmp/km3-mainframework-release-artifacts/m6-c6-006`；source195/public182/C6 13，1显式link，235checksum精确覆盖全regular；当前工作树195regular+symlink匹配，无漂移。Android输入77=76regular+1link，manifest SHA`8584162e96ea0a6a246a314fc6c345d739faa538b7dde625934e2cf9b538df1a`。[source-proof006-001](source-proof006-001.stdout)rc=0。
- Main `f3059b38b6586faf774d127492bfe43981ecf1d8da1f3cd9f34ff80b80c9a37a`；test `844c38e047f468a8e84e0f7cd4ef91089e32283d7a98e9f962e563a13db252e4`。
- source清单`e347604a6894e2015aea5e997733178ceb2f1f7a6a2fdc373ddeae84aa99985e`；public清单`5a8e5772642d5060807bee0b046a33ea6a69abf1debd32bb4b3a0bee5307c65a`；SHA256SUMS `905f85c58814c55098bd61e6a7fd7795a391942908ba7c827475c73cd677e79e`；provenance `a5b05771131f448318e0ce1e9437c03a5360c95d264b7430f9ef10a49ec1787b`。
- 005→006仅3项header相关public变化，179项public不变。原RT `3d2d5d3767b2bafeac540ecbda2d2a593f504e00b7f3b76603c4402a32c465cf`（963728bytes）和patch `9a60a22b96df5e70add174bce1f1703789d28f6476140443da5bb6b37f65ec8d`继承不变，没有重建/重跑原RT测试。
- Main独立实际恢复证据receipt `8c931c6fb3c7d74b5579ec2fe35656b191a223f5026338b709bcb59f0f9ab902`；root-current-production-summary `fa5198b2c7a4f2861fbdc6d4a507463dd24825a4aa61ad415ec72381b18f9d8d`。按main提供的root验收，当前new pair/UID/policy、新PID22806、5/5 header fresh0、selected/pathB/status/四nav与密码absent成立。本worker仅固定这些公开证据SHA，没有运行App或重新宣称自己完成实机验收。

plan的`MAIN_APPROVED_EXACT_BASELINE`仅表示本地006精确source/artifact基础获root核对；plan中的root实际App证明也不授予upload/activate/restore门。C6三阶段、正式业务后无pending检查仍须root独立决定并给fresh10min phase gate。

## 006路径与派生metadata

| 项目 | 精确路径/值 |
| --- | --- |
| incoming | `/opt/km3/.c6-runtime001-input-006` |
| release | `/opt/km3/releases/c6-runtime001-20261108-006` |
| public stage | `/opt/km3/.c6-runtime001-20261108-006`，root:km3 0750 |
| candidate config | `/opt/km3/.c6-runtime001-20261108-006/candidate-device.json`，root:km3 0640 |
| private backup | `/data/km3/c6-runtime001-20261108-006`，root:root0700，原config字节0600 |
| 派生manifest source | `e347604a6894e2015aea5e997733178ceb2f1f7a6a2fdc373ddeae84aa99985e` |
| 派生manifest SHA/size | `68672d3df9a067e12aded786769cad746bb8f1d9877001bae39df1cff215c199` / 36327bytes |
| candidate config SHA/size | `a812b8363940074888a697b7aeddadab1266f06c748db4a63ca16e1b1af08c28` / 4626bytes |

原current/release/config/trust、RT与非RT PID/starttime/ELF expected-before均继承真实只读receipt，**没有假称新006路径已现场不存在**；006路径存在性、板身份/OSboot/文件/服务/依赖/CAN等必须在获准真实执行前重新guard。未来PID、文件或source漂移不被忽略；不能通过改表放行，需root核对准确来源和现场后重新审批绑定。

## Gate与默认行为

backend默认plan现为本目录`board-plan.approved-baseline006.json`。`python3 -B board_backend.py`、`python3 -B incoming_upload.py`与`python3 -B incoming_remote.py`默认均纯本地打印且不连接。006 uploader的current binding仅允许继续进入**精确root gate的校验**；没有有效root gate引用、source/runner/packet/plan SHA和UTC窗口时，执行在本地拒绝，根本不会调用SSH。旧005 gate/packet被006 target/plan/source检查拒绝。

[upload模板](upload-gate006.template.json)和[activate/restore模板](phase-gate006.template.json)仍为null/false，不是批准；未创建任何实际批准gate。upload只准恰四文件预置、无ELF或服务动作；activate/restore仍各需root独立fresh10min门并包含在线证据/无pending/所有writer冻结前提。读取fresh状态、默认新boot/seq、新target模块与原始恢复的算法及RT-only边界完全继承已审核005流程。

## 只对绑定变化做最小验证

[binding-guards006-001](binding-guards006-001.stderr)：6/6 rc=0，0.054s；没有重跑40或9算法测试。

1. 006精确source proof和默认plan输出均匹配、gate关闭。
2. 006四文件packet精确；旧005 packet与混入旧005 prepare均拒绝。
3. backend的006 source/plan/phase批准校验纯本地通过合成对象，错phase/错source拒绝。
4. upload的006 target/plan/source校验纯本地通过合成对象，旧005 gate拒绝，无实际批准时SSH调用数0。
5. AST逐项核对FileTransaction、atomic primitives、Backend/Ops、receiver guard/receive以及packet/argv实现与005相同（改动仅默认文件名/常量绑定/metadata）。[完整绑定diff](bindings-only.diff)。
6. 005工具/f121/packet旧SHA和size全部保持。

测试中的合成gate只存在本地临时目录/内存，明确不是运行批准，临时目录已清理。旧40/40及9/9证据原样保留作为相同算法的验证依据。当前可审source/plan/packet已齐；等待root给具体live gate，本worker不执行后续远端动作。

runtime model/effort/input usage均unknown；130K为parent dispatch估计，不是实测。
