# Existing nginx source-proof discovery — READ ONLY

2026-11-10: strict known-host SSH root@47.102.210.95; no container execution/lifecycle, config changes or raw logs read.

1. `/etc/nginx/nginx.conf` absent on host; initial Python discovery exited FileNotFoundError. No output/config was exported.
2. Root supplied known path `/root/rtmp/nginx.conf`; narrow RAM parser exported only relevant directive definitions: `include /certs/km3-ingress/km3.conf;` and `include /certs/km3-server-ingress/api.conf;`. No access_log, log_format, real_ip_header, set_real_ip_from or real_ip_recursive in this main file.
3. Root authorized specific Docker mount/PID metadata read. First SSH format command was incorrectly shell-quoted and returned Docker errors for extra interpreted arguments, plus PID1060726; corrected command exported only `.State.Pid` and Mount Source:Destination. Relevant mapping `/root/rtmp/certs:/certs`, `/root/rtmp/nginx.conf:/etc/nginx/nginx.conf`, rtmp-server PID1060726. Other mount metadata not used or copied here.
4. Narrow parser read only `/root/rtmp/certs/km3-server-ingress/api.conf` in RAM and exported no relevant directives: no access_log/log_format/include/realip directives. No certificates or private content read.
5. Metadata-only read of `/proc/1060726/root/var/log/nginx/access.log`: symlink target `/dev/stdout`; error.log points `/dev/stderr`. No target stream opened. No `docker logs` or raw requests read/exported.

Result: no explicit existing access format definition and no safe bounded file source verified. Public edge source-address change is UNPROVEN and excluded from claims. No XFF/native172.17 proxy peer inference. Board actual km3-core443 local192.168.43.100 + usb0-only default + fixed-device DB last_seen advance can prove observed backup transport within a correlated window. Root must accept this explicit evidence limit before GO. No extra websocket rotation proposed/executed.
