# B4 public preparation 015 — CLOSED clock boundary candidate

Local source/test clone of root-accepted frozen014 (`956f139ae5597cd0770a2dfa28e82925ca34013dfcd2d64e41cbdf9fea08c4c6`). No actual gate, marker, output, host pin or provenance is copied. No device, network, time-setting or signing action is performed or authorized by this delivery. Old014 and all failed attempts remain unchanged.

The low-level `capture_public_once` and `execute_once` add one optional keyword `newness_clock_mode`, default `HOST_LEGACY`. Default calls and metadata retain the original keys and values. Existing capture default5, LEGACY gesture default, preparation/ready/geometry/UI source predicates, P-256, canonicalization, TTL30000ms, >=24s capture/build and immediate bridge margins stay unchanged.

The actual015 CLI uses literal `G30_READ_BEFORE_TAP_V1`, six shared post-tap seconds and DEEP. `--prior-envelope` is required only for `execute-once`; its exact file SHA participates in the original root input binding, including outer-operator derivation and propagation. There is no CLI clock mode, offset, threshold or arbitrary clock input. G30 mode requires the exact prior envelope and verifies its signature before any UI/clock/tap, allows only that exact historical public Text, and requires a different candidate UUID plus strictly larger sequence.

After original ready and authorization, the same adapter performs exactly one fixed read-only `['shell','date','+%s%N']`. Host wall/monotonic brackets use diagnostic001's strict decimal epoch-nanoseconds parser (2000 inclusive through2100 exclusive), no fallback, and fixed step tolerance100ms plus0.1% elapsed. Root/source/input/hold checks run again before the sole tap. The device lower boundary is `floor(android_sample_ns/1000000)*1000us`, matching Android `currentTimeMillis` ISO-ms resolution. The upper boundary is `floor(android_sample_ns/1000)+floor(monotonic_ns_since_clock_before/1000)+1000us`. It rejects backwards/future device boundaries. It never restamps a payload or applies a global host offset. Host future timestamp/TTL checks still run unchanged.

`signed_after_us` remains the truthful original host value. G30-only metadata adds the exact clock bracket, device lower/upper boundaries, monotonic check instant, source resolution and fixed1000us rounding margin. HOST_LEGACY gains no metadata fields or clock read.

The first post-sign XML is inspected; at most two post-sign trees and one source-verified DEEP gesture share the original six-second budget. There is no deadline extension, blind swipe, retry, recapture/re-sign path, lower threshold or clock/TTL modification.

Run the bounded local validator:

```sh
python3.10 -B docs/协作开发/主框架/证据/M6/independent/B4-clock-boundary-015018/validate_local.py
```

The new independent directory contains raw failed/successful attempts, an operational diff, exact inherited test/fixture lineage and source8/source30 freezes. This candidate stops for root review; actual capture acceptance remains pending.
