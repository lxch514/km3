# M37 PRACTICAL-R1 本地驱动开发回执

工作树 `/home/zakiu/km3-worktrees/ts5009-lift`，基线HEAD `bd6842dda991e333e998170d8675f27966007aea`；源码为未提交改动，精确SHA256见 `SHA256SUMS`，可评审补丁 `source.patch`。仅负责本地定向验证，硬件/ARM/TSan/完整矩阵留给Root后续冻结验收。

## 行为

- typed NodeConfig和C ABI JSON接收并显示stationary_speed_dps=20（0..100）、overspeed_instant_percent=200（101..400）、overspeed_sustained_percent=120（100..instant）、overspeed_sustain_ms=200（1..5000）。配置默认是软件策略，不是厂家认证。未扩大协议发送白名单、行程/速度预算，未改PID/参数写。
- 新Status2（9C/A4 ACK）唯一推进持续超速，严格大于比例才计时；达到持续时间中止，回落清计时。Hazard/Snapshot/旧9A不推进；新Jog/Stop/稳定结束/隔离清计时，反馈过期的间隔重新开始观察。optional起点不将0当未启动哨兵。
- 到位/Stop/Close采用两次新鲜完整Safety周期、速度绝对值≤阈值、相邻位置差≤arrival_tolerance_raw；到位时两次目标误差各自也在位置容差内。0为严格模式，ACK不作到位观察。Close报告增加stability_observation，兼容physical_stop_observed的语义在README注明为容差内稳定。
- fault、未知抱闸、温度、超时/传输等安全测试保留，旧105%/exact-position断言按新边界更新，没有删除安全用例。

## 已运行闸门

| 原始日志 | 命令或范围 | rc | 实际计数 |
|---|---|---|---|
|01-build-first.log|cmake --build build-host --target test_ts5009_36b_controller test_ts5009_bench km3_ts5009_bench -j8|0|首轮构建完成；原始warning保留|
|02-controller-first.log|build-host/drivers/ts5009_36b/tests/test_ts5009_36b_controller|0|36 tests / 3759 checks / 0 failures|
|03-cabi-first.log|build-host/tools/ts5009_bench/test_ts5009_bench|0|667 assertions|
|04-build-final.log|同上j8构建|0|新增四项JSON解析采用范围检查后的显式uint32转换|
|05-ctest-final.log|ctest --test-dir build-host -R '^(ts5009_36b_controller\|ts5009_bench_abi)$' --output-on-failure -V|0|2/2；Controller36/3759，CABI667|
|06-python-native-first.log|PYTHONPATH=tools KM3_TS5009_TEST_LIBRARY=build-host/tools/ts5009_bench/libkm3_ts5009_bench.so python3 -m unittest discover -s tools/ts5009_bench/tests -p test_native.py -v|0|7 tests，无skip|
|07-python-abi-first.log|PYTHONPATH=tools python3 -m unittest discover -s tools/ts5009_bench/tests -p test_abi.py -v|0|7 tests|
|08-python-delivery-first.log|python3 -m unittest discover -s tools/testing/ts5009-bench-delivery/tests -p test_delivery.py -v|0|28 tests|
|09-exports.log|nm -D --defined-only build-host/tools/ts5009_bench/libkm3_ts5009_bench.so.1.0.0|0|8个既有km3_ts5009_bench_* ABI导出，无test hook|
|10-diff-check.log|git diff --check -- [12个所属源码/文档文件]|0|无空白问题|

所有首次测试均rc0，无首败待隐藏；首次构建与最终构建日志分别保留。build-host现有缓存为Debug / KM3_SANITIZER=none。以上仅为本机mock/编译/纯逻辑证据，不是物理抱闸/运动验收。

## 改动清单

- `device/drivers/ts5009_36b/driver/ts5009_36b_controller.hpp`
- `device/drivers/ts5009_36b/driver/ts5009_36b_controller.cpp`
- `device/drivers/ts5009_36b/tests/test_ts5009_36b_controller.cpp`
- `device/drivers/ts5009_36b/CONTRACT.md`
- `device/drivers/ts5009_36b/README.md`
- `device/tools/ts5009_bench/ts5009_bench.cpp`
- `device/tools/ts5009_bench/tests/test_bench.cpp`
- `device/tools/ts5009_bench/README.md`
- `tools/ts5009_bench/tests/test_native.py`
- `tools/ts5009_bench/README.md`
- `tools/testing/ts5009-bench-delivery/remote_install.py`
- `tools/testing/ts5009-bench-delivery/tests/test_delivery.py`

委派路由记录：请求worker / gpt-6.1-sol / high / fork_turns=none；当前可见工具未返回子线程resolved model、effort或last_token_usage.input_tokens，均记unknown，不声称已验证；packet/source估算初始<22K、完成<160K，均非实测。

## Root review补修及最终停写回执

先增回归再修复。`11-review-regression-build.log` rc0；`12-review-regression-before-fix.log`
保留明确首败：CTest rc8、2/2失败；Controller38 tests / 3812 checks / 9 failures，包含
上一9C已过期却清active以及异常时间被计入sustain；CABI在`close(stale_close)!=0`断言失败。
前一轮01..10成功是当时原测试的真实结果，不能替代这次新增边界验收；initial-source.patch、
initial-SHA256SUMS、initial-receipt.md保留那一轮快照。

已修：Controller保存候选9C与92两个时间，第二周期结束同一时刻复核两者仍新鲜且推进；
CABI在second后同一MonotonicUs时刻重验两周期全部Safety时间/新鲜度/顺序。测试独立fake
时钟不sleep：first9C过期，first92仍在边界内，second9C/92新鲜；旧实现确实失败。
速度样本接收时间为0或回退时清持续计时且不启动该样本，瞬时超速依然触发；零/回退各有
sustain和instant路径测试。STOP在单发前清候选及两个候选时间，不加时钟/等待；回归确保
STOP前候选不能与STOP后第一次周期拼接。新动作/隔离/稳定结束也清理完整候选状态。

文档已明确18000dps指令200%瞬时阈值36000dps超int16绝对值上界32768，反馈饱和/回绕
行为未知，不宣称全程峰值或全速保护覆盖。Run/SetBrake表述同步为配置速度容差。
UI只补四项中文配置label，模板两节点显式20/200/120/200，新增真实模板分页显示回归。

|最终原始日志|实际命令/范围|rc|计数|
|---|---|---|---|
|13-review-fix-build.log|cmake --build build-host --target test_ts5009_36b_controller test_ts5009_bench km3_ts5009_bench -j8|0|唯一host构建|
|14-review-fix-ctest.log|ctest --test-dir build-host -R '^(ts5009_36b_controller\|ts5009_bench_abi)$' --output-on-failure -V|0|2/2；Controller39tests / 3824checks / 0failures；CABI676assertions|
|15-review-fix-native.log|PYTHONPATH=tools KM3_TS5009_TEST_LIBRARY=[绝对host库] python3 -m unittest discover -s tools/ts5009_bench/tests -p test_native.py -v|0|7tests，无skip|
|16-review-fix-ui.log|PYTHONPATH=tools python3 -m unittest discover -s tools/ts5009_bench/tests -p test_ui.py -v|0|31tests，无skip|
|17-review-final-exports.log|nm -D --defined-only build-host/tools/ts5009_bench/libkm3_ts5009_bench.so.1.0.0|0|恰8既有ABI，无test hook（包括新增fake clock hook）|
|18-review-final-diff-check.log|git diff --check -- [15个所属文件]|0|无空白问题|

ABI适配7与delivery28见07/08，之后这些测试源及其负责实现未改；本轮不跑完整矩阵。
Python全发现预期45（UI31+native7+adapter7），45为分组计数推算，完整发现留待Root矩阵。
所有源码停写，未提交、未硬件操作、未ARM/TSan；交Root独立评审与冻结。
路由actual input/model/effort仍unknown；这次复用context估计初<160K/完成<195K，非实测。

最终改动文件共15个（包括Root后续显式授权UI同步）：
- `device/drivers/ts5009_36b/driver/ts5009_36b_controller.hpp`
- `device/drivers/ts5009_36b/driver/ts5009_36b_controller.cpp`
- `device/drivers/ts5009_36b/tests/test_ts5009_36b_controller.cpp`
- `device/drivers/ts5009_36b/CONTRACT.md`
- `device/drivers/ts5009_36b/README.md`
- `device/tools/ts5009_bench/ts5009_bench.cpp`
- `device/tools/ts5009_bench/tests/test_bench.cpp`
- `device/tools/ts5009_bench/README.md`
- `tools/ts5009_bench/tests/test_native.py`
- `tools/ts5009_bench/README.md`
- `tools/testing/ts5009-bench-delivery/remote_install.py`
- `tools/testing/ts5009-bench-delivery/tests/test_delivery.py`
- `tools/ts5009_bench/app.py`
- `tools/ts5009_bench/config.example.json`
- `tools/ts5009_bench/tests/test_ui.py`

最终host共享库SHA256：`e69020a08569d44d86c942c70982bb0d760b1b5808e4baf2f2899dfda341f42f`。
