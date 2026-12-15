# 机械模型站点：内网发布与回滚

此服务仅供可信内网查看简化机械模型，不是 CAD 下载站、设备控制服务或现有 Web 的插件。
服务名为 `km3-mechanical-viewer.service`，由部署用户的 systemd user manager 托管。无需 sudo，不修改其他服务或端口。

## 默认配置与边界

- 目标主机 klnserver：已知 `enp3s0` 为 `192.168.1.131/23`，部署用户 `Linger=yes`。默认 URL：[http://192.168.1.131:8796/](http://192.168.1.131:8796/)。
- 只监听一个明确的 RFC1918 IPv4 **地址**，并检查 TCP 实际对端在 `192.168.0.0/23`；不监听通配、公网、IPv6 或环回地址，也不信任任何代理头。自定义地址默认该地址所在 `/24`，可用 `--allow-cidr` 指定包含绑定地址的 RFC1918 网段。源不匹配时直接关闭连接。
- 该服务不按网卡强绑；不要把它接入公开反向代理、端口映射、隧道或公网 DNAT。若内网设备经过 SNAT，服务只能看到转换后的源地址；仅转换后仍在允许网段才会被接受。不可为排查连通性临时放开至公网，若必须跨网由部署人验证完整链路后设计独立网络限制。
- 使用 IPv4 数字 URL（Host 不接受 DNS 名、代理 Host 或缺省）。HTTP 无认证、无加密，当前 ACL 内任何能连接的客户端都能读取白名单。网络边界并非授权系统。
- 仅静态 GET/HEAD；不列目录、不补目录斜杠、不接受请求体、不映射服务代码或发布元数据。当前路径只在每个请求开始时读取；单个下载不会跨版本，发布瞬间跨多个独立请求打开的页面可能需重新加载。静态缓存默认关闭。

## 测试与首次发布

需要 Linux、Python 3.8+ 标准库和已运行的用户 systemd（klnserver 为 Ubuntu 22.04 / systemd 249）。部署应以实际拥有用户服务的账号执行，从仓库根目录运行：

```sh
python3 -B -m unittest discover -s 'docs/机械模型/ops' -v
python3 -B 'docs/机械模型/ops/deploy.py' publish --dry-run
loginctl show-user "$(id -un)" -p Linger
ip -4 address show dev enp3s0
ss -ltn 'sport = :8796'
```

测试只写 `/tmp` fixture、使用内核分配的环回临时端口，不调用真实 user manager；覆盖网络校验、发布白名单、必需文件、链接/异常路径、GET/HEAD 和 MIME、真实 TCP 来源过滤、原子切换、故障恢复、启用顺序以及 unit 不覆盖行为。
Dry-run 不写入文件、不监听、不调用 systemd，只打印地址、待发布文件并检查基本有效性；请人工复核输入是可向内网公开的版本。若 Linger 未开启，停止交付并报告（登出/重启后不保证持久）；脚本不会改 Linger、接口、防火墙或路由。

确认端口空闲（更新时应仅为本 unit 占用）、未做公网转发、白名单正确后，部署人执行：

```sh
python3 -B 'docs/机械模型/ops/deploy.py' publish
python3 -B 'docs/机械模型/ops/deploy.py' verify
systemctl --user status km3-mechanical-viewer.service --no-pager
ss -ltn 'sport = :8796'
```

在一台允许网段内的 **另一台** 客户端，用浏览器打开默认 URL，核对模型、视角、静态回退；也可用终端确认：

```sh
curl --noproxy '*' -fIsS http://192.168.1.131:8796/
curl --noproxy '*' -fIsS http://192.168.1.131:8796/assets/model.glb
curl --noproxy '*' -sS  -o /dev/null -w '%{http_code}\n' http://192.168.1.131:8796/assets/
```

预期前两个返回 200，响应头包含 `X-KM3-Release`；GLB 的类型是 `model/gltf-binary`；第三个返回 404。若需验收跨网拒绝，从**已知真实源地址**在允许网段之外的受控客户端访问，应该拿不到 HTTP 内容；用转发头模拟此测试无效。实际重启持久性只能由部署人安排重启后再运行 `verify` 实证，脚本不会重启主机。

改用其他网段的**本机已有**地址示例：

```sh
python3 -B 'docs/机械模型/ops/deploy.py' publish --dry-run --bind 10.20.30.41 --allow-cidr 10.20.30.0/24 --port 8796
```

去掉 `--dry-run` 才会实际启用。不会使用 `3080`、`8088`、`3009`、`8788`。

## 发布内容及更新

- 源只从本站 [site](../site/) 选择：根目录的 `index.html` / `styles.css` / `app.js`；`assets/` 直接子文件中的 `scene.json`、`model.glb`、`*.webp`、`*.png`、`*.svg`；`vendor/` 允许独立的 `.js` / `.mjs` 与以 LICENSE 命名的许可证，例如 `LICENSE`、`THREE-LICENSE.txt`。隐藏路径、`build/`、`build-*`、`node_modules/` 不发布，vendor 的锁文件与 source map 也不发布。常规资源文件名仅允许 ASCII 字母、数字、点、下划线、连字符，并以字母或数字开头。
- 原样复制上一级 [README.md](../README.md) 为 `/reference.txt`；不会取站点目录中同名文件。仓库、原 STEP、工程 CAD、构建目录均不复制。白名单是文件分类，不是对允许资产的内容脱敏；备份、材料或参数不得改名后混入白名单。
- 版本根：`${XDG_DATA_HOME:-$HOME/.local/share}/km3-mechanical-viewer`（自定义 XDG 路径必须是绝对路径）。当前版本是 `current`，指向 `releases/<版本号>`。版本内仅 `public/` 对 HTTP 开放；服务代码和网络设置是独立的私有文件。发布根权限 0700，版本文件 0400。不要手改任何 release 或 `current`。
- 用户 unit 安装在 `${XDG_CONFIG_HOME:-$HOME/.config}/systemd/user/`，用户管理器必须能看到相同 XDG 配置目录。若有同名单元或额外覆盖，与脚本不一致时不会接管；请人工审核，勿覆盖其他服务。
- 更新重复执行 `publish --dry-run`，然后 `publish`（若曾自定义地址/网段/端口，重复提供同一参数）。先验证并复制到临时版、再原子换指针，脚本对更新持锁；同一监听策略和服务代码时无需重启。启动或健康检查失败自动恢复原指针，必要时重启原服务；改监听策略或服务代码的切换可能短暂中断。若恢复动作也因 systemd 或端口冲突失败，脚本会明确提示，并应按下面命令人工核查。
- 不自动删除历史版本或失败候选，每次发布占一份完整文件空间。若需清理，由运维人线下归档和审核，保留活版本及已验收的回滚点。面向安全的历史回滚时须注意：旧版恢复时网络策略和服务代码也恢复。

## 看状态、回滚、停用

```sh
python3 -B 'docs/机械模型/ops/deploy.py' list          # * 标出当前版本
python3 -B 'docs/机械模型/ops/deploy.py' verify --offline
journalctl --user -u km3-mechanical-viewer.service -n 50 --no-pager
python3 -B 'docs/机械模型/ops/deploy.py' rollback '<版本号>'
python3 -B 'docs/机械模型/ops/deploy.py' verify
python3 -B 'docs/机械模型/ops/deploy.py' disable       # 停止并禁用开机启动，保留当前和历史发布
```

重新启用某个已验证版本请列出版本后用 `rollback <版本号>`；发布工作区的新快照则再次用 `publish`。文件都在部署用户的目录下，退出会话不影响已启用且启用 linger 的服务。
