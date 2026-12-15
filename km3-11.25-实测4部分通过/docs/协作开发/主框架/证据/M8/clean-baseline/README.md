# M8 干净基线证据

基线 HEAD `d1027211a5aa023da0dc06e8a484209f96610368` 是既有 pi-sync-bot 提交；19 个指定文件已由该提交覆盖，并非本次创建，未制造空提交。`coverage.json` 记录逐文件 blob、提交覆盖和命令及退出码。

`device/`、`server-tools/`、`android/` 保存通过敏感内容候选扫描的原始文本日志和摘要；`root-acceptance.json` 是主会话验收结果。`source-manifest.json` 逐项记录外部原件 SHA-256 与复制情况，扫描有疑点的文件只保留外部路径和 SHA，不在仓库复制。外部原件位于 `/home/zakiu/km3-artifacts/M8/clean-baseline/`，准备阶段原件位于 `/home/zakiu/km3-artifacts/M8/baseline-prep/`。仅保留文本证据，不包含构建产物、源缓存或状态转储。
