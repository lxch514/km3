# mock_thruster 软件契约

运行在非RT唯一owner；实现M1 IDriver，能力为 SetThrusterPercent。只更改内存，不开总线、不发帧。
限值与停止策略来自配置；未批准停止返回ECommandRejected。普通与停止结果槽分开，停止不受普通队列满影响。
feedback_reached仅表示模拟值达到；write_ack只产生模拟写确认、无实测值；unconfirmed到截止为Unknown。
DriverHost确保逐票据终态保留、停止锁存、取消仅未发普通动作、同pending停止ticket合并和core多command_id扇出。
析构不产生动作；POD只在进程内复制，网络/鉴权/安全策略不属于本型号。
