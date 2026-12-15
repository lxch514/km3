# OID-HRZH3506-17M65536-D315VW

台架使用欧艾迪 EI08 的 17 位单圈、16 位无符号多圈只读位置协议。编译目标
`km3_drv_oid_ei08_tamagawa`，接口见
[驱动头文件](include/km3/drivers/oid_ei08_tamagawa.hpp)，
[协议与现场边界](CONTRACT.md)。

驱动自带离线用例，使用内核伪终端和已知帧；不会打开真实串口。
