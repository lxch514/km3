# 恢复后的完整实物验收副本

保持 reviewed `acceptance-followon` 的完整 J1–J7/B1 + normal Close/Destroy 算法与 J6 unverified 分类；新 source/lib/manifest/config/install pins 已按 Root 独立 review 精确冻结，见 `frozen-pins.json`；任何 PENDING、不完整或不匹配 pins 均在真实入口执行 OS 命令前拒绝。复制出的87个 fake case仅修正一处 outer-exit测试的完整 fake pins，使它能进入被测试的故障清理路径；旧 helper/test/证据保持不变。

Root 在 recovery-prep 成功、进程 OS 退出、独立零监听和历史物理状态确认后运行本副本。Root 独立将最终返回位置与历史目标 node1 `-40053raw / Released`、node3 `204274raw / Applied` 比较，位置容差≤100raw。这里保留正常会话捕获 origin、临时±36000raw观察包络及100000raw/节点、200000raw总预算；实际受载机械范围仍须人类判断。

J2 3600raw@3600dps，J4/J6 18000raw@3600dps，回程沿用最多三段原策略。默认 stationary20dps、arrival100raw、overspeed200%瞬时或120%持续200ms，严格配置仍保留。目标前停止若未实现，helper 保持整轮success=false/electrical_success=true/J6 unverified；必须同时报告“途中 STOP 后越过目标，目标前停止实测未达成”，不宣称物理急停验证成功。参数读写和自动上电循环均不属于本助手范围。

离线验证：`PYTHONDONTWRITEBYTECODE=1 python3 -m unittest discover -s docs/协作开发/主框架/证据/M37/PRACTICAL-R1/acceptance-final -p test_physical_acceptance.py -v`。测试不接触硬件，也不构成实物验收。
