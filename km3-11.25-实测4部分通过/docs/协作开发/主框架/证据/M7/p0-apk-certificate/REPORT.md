# P0 APK 公开签名预检

仅采集公开 APK 文件及签名信息；未安装。签名一致满足计划中的同证书升级条件，但不代表安装或其他验收已经完成。

以下命令中的 `adb` 为 `/home/zakiu/Android/Sdk/platform-tools/adb -H 127.0.0.1 -P 5037 -s 192.168.0.199:1234`，`apksigner` 为 `/home/zakiu/Android/Sdk/build-tools/34.0.0/apksigner`。返回码均为 0。

```text
argv: adb get-state
device

argv: adb shell pm path com.km3.console
package:/data/app/~~dGvi4LS9ixTgiuYNvFu4Kg==/com.km3.console-RujxCJaUbqDz22Jc9k41YA==/base.apk

argv: adb shell sha256sum /data/app/~~dGvi4LS9ixTgiuYNvFu4Kg==/com.km3.console-RujxCJaUbqDz22Jc9k41YA==/base.apk
1147abb7c82f06daeca77b6fd1a325599e24e3b18c9c80794a31a29d58280d61

argv: adb pull /data/app/~~dGvi4LS9ixTgiuYNvFu4Kg==/com.km3.console-RujxCJaUbqDz22Jc9k41YA==/base.apk /home/zakiu/km3-artifacts/M7/android/installed-before/base.apk
1 file pulled, 0 skipped; 22673567 bytes

argv: sha256sum /home/zakiu/km3-artifacts/M7/android/installed-before/base.apk /home/zakiu/km3-artifacts/M7/android/km3-console-p0-debug.apk
1147abb7c82f06daeca77b6fd1a325599e24e3b18c9c80794a31a29d58280d61  installed-before/base.apk
27bb04dc016bf2d3e17e0a123bd4686da59d987c9d549f196c0c1e710422a96c  km3-console-p0-debug.apk

argv: apksigner verify --print-certs /home/zakiu/km3-artifacts/M7/android/installed-before/base.apk
Signer #1 certificate DN: C=US, O=Android, CN=Android Debug
Signer #1 certificate SHA-256 digest: 9e76304b1179aefc9f81ad46dc8e4be1e7d05bab93c01b4312f5597f8605612b
Signer #1 certificate SHA-1 digest: 52938c15063ac2ccb66828d15ba7b55f14bf00d4
Signer #1 certificate MD5 digest: 50f244c5b96b16f6c62bd743573a464a

argv: apksigner verify --print-certs /home/zakiu/km3-artifacts/M7/android/km3-console-p0-debug.apk
Signer #1 certificate DN: C=US, O=Android, CN=Android Debug
Signer #1 certificate SHA-256 digest: 9e76304b1179aefc9f81ad46dc8e4be1e7d05bab93c01b4312f5597f8605612b
Signer #1 certificate SHA-1 digest: 52938c15063ac2ccb66828d15ba7b55f14bf00d4
Signer #1 certificate MD5 digest: 50f244c5b96b16f6c62bd743573a464a
```

设备文件与本地副本 SHA-256 一致；两个 APK 均输出单个签名者，证书 SHA-256 一致。新 APK 的 SHA-256 与预期一致。
