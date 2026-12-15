# Header age display fix 001

A snapshot arriving after the last one-second UI tick could be incorrectly labelled `接收时间未知`. The existing timer remains the invalidation source; the header samples `elapsedRealtime()` when calculating the label for each changed snapshot or tick. A null snapshot remains `尚无有效状态`; a nonpositive or genuinely future receipt time remains `接收时间未知`. No freshness, control, signature, router, repository, or timer policy changed. The navigation fix remains present.

The only changed inputs relative to `/tmp/km3-postselect-nav-1lsbbbql/inputs.json` are `ConsoleApp.kt`, `UiPolicy.kt`, and `UiPolicyTest.kt`. The latter checks a prior tick at 1000 ms, receipt at 1100 ms, render at 1200 ms yielding `0 秒前收到`, future/nonpositive/null boundaries, and the advancing floor-second display.

`build.command.json`, `build.stdout`, and `build.stderr` record the exact offline JDK 17 Gradle invocation, exit code and raw output. It ran the six named suites in the receipt and assembled debug and debug AndroidTest APKs: rc 0, BUILD SUCCESSFUL in 39s, 91 tasks (52 executed, 39 from cache). The six JUnit XML files and `jvm-results.json` record 45 tests, 0 failures, 0 errors, 0 skipped. Instrumentation was compiled and packaged only, not executed.

`inputs.json` records all 77 explicitly copied input entries; `manifest.json` records zero workspace and frozen input drift after the build and confirms `android/app/src/main/proto` is a symlink to `../../../../device/proto`, resolving to the frozen proto directory. Toolchain and Gradle cache are local dependencies, not included in the snapshot. Frozen root: `/tmp/km3-header-age-_vtk912v`.

- Main APK SHA256: `f3059b38b6586faf774d127492bfe43981ecf1d8da1f3cd9f34ff80b80c9a37a`.
- AndroidTest APK SHA256: `844c38e047f468a8e84e0f7cd4ef91089e32283d7a98e9f962e563a13db252e4`.
- Both verified signer certificate SHA256: `9e76304b1179aefc9f81ad46dc8e4be1e7d05bab93c01b4312f5597f8605612b`.

Certificate command outputs and return codes are retained. The initial certificate-check launch failed because build-tools 35.0.0 was absent; the installed 34.0.0 verifier then returned rc 0 for both APKs. The build itself succeeded on its first attempt. No ADB, installation, device execution, network, or deployment was performed; runtime acceptance remains for the main session.
