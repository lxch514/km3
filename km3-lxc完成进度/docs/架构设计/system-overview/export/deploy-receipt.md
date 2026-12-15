# 部署回执：km3 架构图 → https://km3.robot.klnzz.com/overview/

- 执行时间：2026-11-05 21:25–21:27 CST（服务器时钟 13:25–13:27 UTC）
- 执行者：deployer（teammate；共享任务 `task-7`）
- 目标机：`root@47.102.210.95`（SSH 密钥，BatchMode）
- 入口：容器 `rtmp-server`（nginx/1.23.2），主配置 `/root/rtmp/nginx.conf` → 容器 `/etc/nginx/nginx.conf`
- 变更面：**仅** `/root/rtmp/certs/km3-ingress/km3.conf`（同 inode 写入）+ **新增** `/root/rtmp/certs/overview/`
- 未重启 / 未重建 / 未 stop 任何容器；未改主配置；未改 km2 任何 vhost / 证书 / 挂载

## 1. 静态文件

宿主 `/root/rtmp/certs/overview/`（目录 mode 755, root:root）→ 容器只读挂载 `/certs/overview/`

| 文件 | 字节 | sha256 | 权限 |
| --- | ---: | --- | --- |
| `index.html` | 1301 | `8ceaba184a5b689cea6f437bac669fc453fccf64f4b2a2e4ba8e6b597a85ab45` | 644 root:root |
| `km3-overview.html` | 854743 | `3cff634be0de33440f6cc078be0c37eaf82b6c79addc8c3e156e18d53de538ba` | 644 root:root |
| `km3-device-layer.html` | 879423 | `3bc08a562a68df0c1b58af8c934883cd3f5b1511b500855705d16b1025b1d531` | 644 root:root |
| `robots.txt` | 35 | `ef69ae27a8726182b3e88e6bd404420f94bc365de1ddc658f6cdbf34fbb78c46` | 644 root:root |

两个 HTML 的 sha256 与本地 `docs/架构设计/system-overview/` 下原件逐字节一致（上传后、下载后各校验一次）。
nginx worker 以 65534 运行，`/certs`(755)/`overview`(755)/文件(644) 可读。

## 2. km3.conf 变更

| 项 | 值 |
| --- | --- |
| 改前 sha256 | `6668f959807b0318856bb820f1cd16650eaf095c3332e9c7ede8e8e948532306`（1929 B） |
| 备份 | `/root/rtmp/certs/km3-ingress/km3.conf.bak-20261105-212605`（mode 600，sha256 同改前） |
| 改后 sha256 | `8342094ad50f4b698264948ef68f46ffd4694488066b76f9c71c9da12b90ca68`（2345 B） |
| inode | 788341 → 788341（**同 inode**，用 `cat km3.conf.new > km3.conf` 截断重写，未 `mv`） |
| 属主/权限 | root:root / 600（未变） |

插入位置：443 server 块内、`location / {` 之前（新文件第 45–55 行），diff 仅 +11 行：

```nginx
    location = /overview { return 308 /overview/; }
    location ^~ /overview/ {
        alias /certs/overview/;
        index index.html;
        default_type text/html;
        charset utf-8;
        add_header X-Robots-Tag "noindex, nofollow" always;
        add_header Cache-Control "no-cache" always;
        add_header X-Content-Type-Options "nosniff" always;
        limit_except GET HEAD { deny all; }
    }
```

## 3. 配置校验与生效

```
$ docker exec rtmp-server nginx -t
nginx: the configuration file /etc/nginx/nginx.conf syntax is ok
nginx: configuration file /etc/nginx/nginx.conf test is successful

$ docker exec rtmp-server nginx -s reload
2026/11/05 13:26:08 [notice] 253#253: signal process started
RELOAD_EXIT=0
```

只有 `nginx -t` 成功（T_EXIT=0）后才执行 reload；未重启容器。

## 4. 验收（本机执行，2026-11-05 21:26 CST）

```
=== 1) /overview/ ===
200 text/html; charset=utf-8
=== 1b) /overview (no slash) ===
308 redirect=https://km3.robot.klnzz.com/overview/
=== 2) assets ===
/overview/km3-overview.html -> 200 text/html; charset=utf-8 size=854743
/overview/km3-device-layer.html -> 200 text/html; charset=utf-8 size=879423
/overview/robots.txt -> 200 text/html; charset=utf-8 size=35
=== 3) content sha256 ===
3cff634be0de33440f6cc078be0c37eaf82b6c79addc8c3e156e18d53de538ba  -
3bc08a562a68df0c1b58af8c934883cd3f5b1511b500855705d16b1025b1d531  -
=== 4) zh-CN / utf-8 ===
1
00000000: 3c21 444f 4354 5950 4520 6874 6d6c 3e0a  <!DOCTYPE html>.
00000010: 3c68 746d 6c20 6c61 6e67 3d22 7a68 2d43  <html lang="zh-C
=== 5) regression ===
dev.robot.klnzz.com -> 200
staging.robot.klnzz.com -> 200
prod.robot.klnzz.com -> 200
km3.robot.klnzz.com -> 200
admin.robot.klnzz.com -> 302
admin with -L -> 200 final=https://admin.robot.klnzz.com/admin
=== 6) headers ===
HTTP/1.1 200 OK
Server: nginx
Content-Type: text/html; charset=utf-8
Content-Length: 1301
X-Robots-Tag: noindex, nofollow
Cache-Control: no-cache
X-Content-Type-Options: nosniff
Accept-Ranges: bytes
=== 7) tls ===
subject=CN = km3.robot.klnzz.com
notBefore=Nov  4 06:10:51 2026 GMT
notAfter=Feb  2 06:10:50 2027 GMT
```

补充证据：

```
POST /overview/ -> 403                    # limit_except GET HEAD 生效
HEAD /overview/km3-device-layer.html -> 200
index content-type -> 200 text/html; charset=utf-8
km3 dashboard login page -> 200 text/html; charset=utf-8
http://km3.robot.klnzz.com/overview/ -> 308 https://km3.robot.klnzz.com/overview/
```

容器状态（reload 前后一致，均未重启）：

```
km3-driver-dashboard | Up 29 hours (healthy)
km2-emqx-staging     | Up 7 weeks
km2-emqx-prod        | Up 7 weeks
km2-emqx-dev         | Up 8 weeks
km2-emqx-identity-test | Up 3 months
rtmp-server          | Up 6 weeks
```

主配置未动：`/root/rtmp/nginx.conf` mtime=2026-11-04 14:52:16，sha256 `ffd920eb8e466ff5e5f11ee671660e8441f5a665571fef21319d13015d491f6f`。

## 5. 回滚（已写好，未执行）

```sh
# 1) 同 inode 恢复备份（不要用 mv，避免容器仍指向旧 inode）
cat /root/rtmp/certs/km3-ingress/km3.conf.bak-20261105-212605   > /root/rtmp/certs/km3-ingress/km3.conf
# 2) 校验必须通过
docker exec rtmp-server nginx -t
# 3) 仅在 -t 通过后 reload
docker exec rtmp-server nginx -s reload
# 4) 静态目录可整体删除（不影响 km2）
rm -rf /root/rtmp/certs/overview
```

回滚后 `km3.conf` 应为 `6668f959807b0318856bb820f1cd16650eaf095c3332e9c7ede8e8e948532306`。

## 6. 偏差与观察

1. `/overview/robots.txt` 的 Content-Type 是 `text/html; charset=utf-8`（不是 `text/plain`）：
   主配置 `/root/rtmp/nginx.conf` 的 `types{}` 块未定义 `txt`，片段按任务书使用 `default_type text/html`。
   与本次验收期望（200 text/html）一致；robots 解析按内容进行，不受影响。
   若需 `text/plain`，需在**主配置**的 `types{}` 里加 `text/plain txt;`（本次未改主配置，超出授权范围）。
2. 本次只新增子路径 `/overview/robots.txt`，站点根 `/robots.txt` 未改动（不在任务范围）；实际屏蔽由 `X-Robots-Tag: noindex, nofollow` 承担。
3. 服务器上临时辅助脚本 `/root/apply-km3-overview.sh` 已删除；除 `overview/` 目录与 `km3.conf.bak-*` 备份外无其他新增。
4. 本地仓库仅新增本回执文件，未 `git commit`。
