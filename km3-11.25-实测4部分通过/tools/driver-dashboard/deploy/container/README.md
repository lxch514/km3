# km3 容器部署准备（仅本地 review，未部署）

最终域名 **km3.robot.klnzz.com**，用户已在 robot.klnzz.com 控制台新增 **km3 A→47.102.210.95 / TTL600**，Lead验证双权威及远端解析。没有增AAAA或改旧记录。本agent仅本地合法CLI维护、镜像构建/保存/隔离冒烟，未SSH、未签发证书、未写DNS或安装timer；远端由独立deployment agent获Lead逐阶段批准。依据 [云端任务书](../../../../docs/研发看板/云端部署任务.md)。

## 最新授权与本地维护事实

1. 用户已确认DNS、允许新增项目/文档本地快照commit不push，并给出ACME邮箱 `z2337070680@163.com`。Lead已提交快照 `0ee1967`；本agent没有二次commit/push。
2. clean快照上固定 `vibestart-cli@0.2.0 add docker --dry-run --json` exit0/ok:true/planned，然后 `add docker --yes --no-install --json` exit0/ok:true/needs-install，无conflicts，CLI写入deployment:docker，未手改record。有意延后安装以避免生成器全工程格式化；其next安装/check/knip/unit链随后真实exit0（120文件格式、77文件lint/type、19unit）。原JSON存本机ignored `.oil-ui/driver-dashboard/docker-add-preview.json` 和 `docker-add-result.json`。manual README按下述部署要求窄移植，拒绝示例host3000/公开signup/预建admin等不适用行为。
3. 官方Node slim/Certbot registry连接超时，未用mirror/未知凭据。业务采用已批准受信离线路径：cached官方Ubuntu22.04 digest + 官方Node26.13.0 tar固定SHA + Ubuntu已核验libatomic COPY入镜像；不依赖宿主runtime bind。ACME固定工具proof由独立owner准备，不能用业务image代替工具image。
4. **本地业务image已build、无公网隔离smoke、docker save及load身份复核**，证据如下；这不是远端上线。后续远端入口/证书/续期与旧km2回归仍须对应阶段真实验收。

旧[原生systemd/非空库模板](../README.md)不是本机选定部署路径；不沿用CLI预建首admin/非空数据库前置。

## 本地镜像证据与复现

[官方生成后窄适配Dockerfile](../../Dockerfile)、[Compose](../../docker-compose.yml)、[最小构建白名单](../../.dockerignore)：没有外部syntax frontend、apt/npm下载或源码容器编译。只有预先验证的server dist与五个runtime文件能进入构建上下文。

```sh
# 工程根执行；runtime-material必须是经以下SHA核实的最小ignored目录。
vp run build
docker buildx build --load --pull=false --network=none --provenance=false \
  --build-context runtime-material=/home/zakiu/km3/.oil-ui/driver-dashboard/runtime-build/context \
  --tag km3-driver-dashboard:0ee1967-node26 .
# 部署只使用load后核验的不可变实际ID，不使用可变tag上线。
KM3_IMAGE=sha256:VERIFIED_ACTUAL_IMAGE_ID docker compose config --no-env-resolution --quiet
```

- 基础镜像 `ubuntu@sha256:0e0a0fc6d18feda9db1590da249ac93e8d5abfea8f4c3c0c849ce512b5ef8982`。
- 官方 `https://nodejs.org/dist/v26.13.0/node-v26.13.0-linux-x64.tar.xz` SHA256 `d28a96af6c38596f6d9d97c0ee531c13d238d757742387d1928de822d959e997`；仅抽bin/node与LICENSE。node二进制SHA256 `0adde40d1b7dfa57c8bc83cbc319758c3ec6ebba21363bb2fa752ea6b267ad1b`。
- libatomic1:amd64 `12.3.0-1ubuntu1~22.04.3`，dpkg verify无差异，单个库SHA256 `d4a3c900a38ad280bb34003fbf8326fff53229d4bc4fc368bd48783b74680a36`，其copyright一同COPY；image内再次sha256sum check，不用宿主动态bind。
- archive本机路径 `/home/zakiu/km3/.oil-ui/driver-dashboard/image-artifacts/km3-driver-dashboard-0ee1967-node26.tar.gz`；SHA256 `1367014b9e6026680099630c2dc713fae255576eb0ec70f080d3fb68119f1b27`。压缩81,145,199B，save tar81,713,664B，层解包合计234,837,504B，业务A保守峰值预算500MiB（ACME另计）；禁止只看compressed image size当解包用量。
- manifest digest及本机Docker29 actual inspectID `sha256:d373a9775d02130ca4c129030ed5dbd1e8a24e7c2af083f078bf47e9ed1052ed`；config digest `sha256:1440a7307be8fb57d275b80f5bfb3974c83170271ce63cac3201cc2801f1e8bf`。本机save再load实际ID未变。远端store可能返回manifest或config标识，load后必须比对archive SHA与manifest→config→RootFS layers链，再把**远端实际inspectID**填KM3_IMAGE，不能盲用本机ID或任意tag。
- 本机smoke真正运行image（无host runtime bind）：UID10001/read-only/capdrop/network none/noports，临时持久volume0700，首次Token0600/validate不消费、无账户、health精确、401/signup403/坏Origin403、27种子/integrity、5个JS/CSS MIME；停启持久读回且未初始化Token轮换通过。临时容器/volume/env均finally移除。详证据本机ignored `image-artifacts/backend-image-smoke.json`、`backend-image-layers.json`。

## 受控运行合约（已合法生成并窄适配）

- 新容器`km3-driver-dashboard`，数字UID/GID10001:10001，单副本；`DEPLOYMENT_MODE=container HOST=0.0.0.0 PORT=4631`均显式配置，native仍默认loopback。
- **不publish host port、无host network**。专用internal bridge`km3-private`（远端显式`--internal`新建，Compose external引用，不改变Nginx原默认路由）只有后端和既有`rtmp-server`，稳定alias`km3-driver-dashboard`；旧Nginx只network connect，不restart/recreate，保留旧default bridge。
- read-only rootfs、cap-dropALL、no-new-privileges、tmpfs/tmp≤32MiB、pids128、memory512MiB、CPU0.5；json-file日志10MiB×3。不挂Docker socket/rootfs/旧km2路径到后端。
- 主机`/var/lib/km3-driver-dashboard/data`→`/data`，必须0700/10001且非symlink；`DATABASE_URL=/data/dashboard.sqlite`。配置[安全示例](driver-dashboard.env.example)放`/etc/km3-driver-dashboard/app.env`，root0600；独立随机secret≥32，HTTPS origin精确新域名。
- 空库自动迁移、27条幂等种子、24h一次性首admin Token；不拷本地库/env，不CLI抢先建管理员。Token旁文件0600，只通过人类认可的私密通道交本人，不进日志/argv/Git/截图；未初始化重启会轮换。
- 本地owner完成最新type/lint/unit/API/e2e与Web→Server构建，只打包完整Server dist（mjs分块、migrations、data、public/index.html和assets），云机不npm install/编译源码，不携带依赖/用户数据库/秘密。

## 阶段清单与停点

| 阶段        | 操作与必须证据                                                                                                                                                                                                            | 停点                                       |
| ----------- | ------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- | ------------------------------------------ |
| 0 容量/基线 | root95%仅2.1GiB；核实镜像压缩/解包、包、双release、SQLite WAL/一致备份/ACME与日志预算。完成仍≥1GiB，过程绝不<500MiB；不清旧日志/images/km2数据。记录四域200/200/200/302、证书指纹、PID/start、容器StartedAt、原配置hash。 | 不足只报告扩盘/用户明确清理，禁止prune。   |
| 1 新后端    | CLI合法Docker模板窄适配、trusted pinned image；仅新增km3目录/网络/容器。核验10001、0700、无PortBindings、healthy、首启状态未配置、匿名401/signup403、坏Origin拒绝，不消费真实Token。                                      | Lead确认A。                                |
| 2 HTTP01    | 仅新增精确km3 HTTP片段、私有webroot和原http block一行include；同inode写，容器nginx -t后仅graceful reload，四域回归。外部probe内容精确且无DNS/AAAA冲突。                                                                   | Lead确认B。                                |
| 3 免费证书  | 用户确认邮箱、官方Certbot pinned digest预载；HTTP01 staging probe后production issue。新SAN仅km3域、chain真实信任、有效期>7天、key匹配；不复用旧证书。                                                                     | Lead确认C，首次签发不reload。              |
| 4 HTTPS     | 只切新km3片段为TLS1.3，nginx -t→reload；外部SAN/chain/期限、健康精确identity、匿名401/signup403/Origin、JS/CSS真实MIME，旧四域/证书/服务不变。                                                                            | Lead确认D，再安全交首启链接。              |
| 5 续期      | staging dry-run后安装新专属timer；仅证书变化test→reload，失败恢复指向；监控到期/退出/容量。                                                                                                                               | 真实签发/演练/外部验证不得由本地unit替代。 |

## 入口文件与single-file bind

现`/root/rtmp/nginx.conf`为单文件ro bind→`/etc/nginx/nginx.conf`，原hash `838953624da3235e9387697b9468582e220af04b7b94950440435afd86f0667c`。**禁止原子rename该宿主文件**（容器仍读旧inode），禁止全配置覆盖/泛replace。

- [include工具](nginx-include.py)默认仅计划；原hash不变时，必须显式传 `--http-line 48 --http-end-line 508`，核验唯一http开始行及最终单独闭合行。只在第508行最终右括号之前新增一行 `include /certs/km3-ingress/km3.conf;`，位于全部旧server之后，保留原80/443默认站点及默认TLS握手顺序；不新增default_server、不改旧协议行或任何旧字节。错误结束行、内部server闭合行、hash变化一律拒绝，不使用泛parser。备份目录root0700、文件0600且不覆盖；获准apply同inode+fsync。工具不自动test/reload。restore也须相同起止行，只接受本次完整候选，不覆盖后续其他修改。
- 在已目录bind的`/root/rtmp/certs/km3-ingress`新增[HTTP片段](nginx-http.conf)为km3.conf及[proxy片段](nginx-proxy.conf)为proxy-common.conf，root0700/文件0600；后续新片段可以原子切换，不改主config。HTTPS用[独立片段](nginx-https.conf)，新cert路径`/certs/km3.robot.klnzz.com/current/`。
- HTTP01的`root /well-known/km3.robot.klnzz.com`对应主机同名子目录；目录0755、challenge文件0644，worker65534只读。challenge优先，HTTP其它location才308；不可server级return盖住challenge。
- TLS1.3、独立限流/64KiB、敏感路径404、access_log off。Docker127.0.0.11动态解析alias，非容器127.0.0.1。固定Host、覆盖XFF、不信任互联网转发头，不设父域Cookie。不restart旧容器。

## ACME/续期文件

[工具](km3-acme.py)只HTTP01、无DNS API/standalone/通配SAN；[配置](renewal.conf.example)部署到root0600的renewal.conf，脚本/root服务不可被应用UID修改。私有账户/config/work/logs在新`/var/lib/km3-driver-dashboard/acme`；临时Certbot非root10001、read-only/capdrop/tmpfs/资源约束，镜像必须预载且--pull=never，不挂socket/不publish端口/不连业务私网，完成删除。

```sh
# 仅供另行review后的远端agent执行；本地没有执行以下签发操作。
python3 /etc/km3-driver-dashboard/tools/km3-acme.py check-config
python3 /etc/km3-driver-dashboard/tools/km3-acme.py probe     # staging首验，不发部署证书
python3 /etc/km3-driver-dashboard/tools/km3-acme.py issue     # 正式新SAN，初次不reload
python3 /etc/km3-driver-dashboard/tools/km3-acme.py dry-run   # staging续期演练，不reload
```

工具只输出安全状态；检查SAN/chain/key匹配后，复制fullchain/key到新域名的root0700版本目录（key0600），原子relative current切换；父目录bind可见。renew仅指纹变化nginx -t→reload，失败恢复旧current并test/reload；不重启。启用[service](km3-driver-dashboard-renew.service)/[timer](km3-driver-dashboard-renew.timer)前须真实演练，记录服务器时区：每日03/15时检查+随机45min，不是每次签发。root renew服务可操作Docker socket以控制临时工具与nginx，**后端永远拿不到socket**。

## 备份/回滚

SQLite用官方backup API一致snapshot或明确停写关闭后备份并integrity_check；不能cp在线主db。回滚只新km3容器/image/vhost/network，旧km2配置/证书/数据不删不改；新片段回HTTP404或最后已验版→test/reload→四域回归。移除include仅同inode精确候选恢复；disconnect新network须确认不再使用且获准。DB schema兼容和接受丢失备份后编辑需人类单独确认，不静默覆盖。证书/数据保留取证，删除另授权。

## 本地验收与当前未验

```sh
PYTHONDONTWRITEBYTECODE=1 python3 -m unittest discover -s deploy/container -p "test_*.py" -v
```

18项unit（配置digest/邮箱/未知键拒绝、容量闸、工具cap/port/socket约束、命令超时/OSError回滚与失败状态、重复issue拒绝、include末尾顺序/闭合行拒绝/旧字节及同inode恢复）通过；Python语法通过。文档vp fmt --check通过；纯README的vp check因无可lint TS文件exit1如实保留。systemd-analyze verify本机exit0，仅宿主已有netplan权限/snapd未知键警告，与新增单元无关。

**本agent未做：远端部署/SSH、真实HTTP01/证书/续期、线上nginx配置/reload、外部TLS/业务、km2前后回归、真实首admin交付。** Lead/独立远端agent的当前结果另行记录，不能将本地测试当远端成功。合法CLI维护、当前本地镜像构建/冒烟与DNS授权状态见上文；不得隐式越过后续阶段停点。
