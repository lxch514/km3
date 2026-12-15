# WTGAHRS02A 诊断入口

[吊点与 IMU 诊断台架](../../../../tools/suspension_imu_bench/README.md)提供独立的姿态与
版本只读诊断。生产服务占用同一串口时不得并行打开台架。离线使用 `wtgahrs02a` 的
PTY 用例验证固定报文与 CRC，使用 `test_aux_suspension_imu` 验证生产姿态与过期状态。
