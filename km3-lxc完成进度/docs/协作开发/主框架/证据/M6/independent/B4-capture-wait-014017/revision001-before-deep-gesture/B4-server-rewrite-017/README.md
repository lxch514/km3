# B4 server rewrite 017

CLOSED, local source clone of frozen 015 using preparation 014. The actual operator explicitly passes `capture_seconds=6`; its root-bound exact `CONSTRAINTS.capture_budget_seconds` is also 6. This is the sole nonalias operator change. The native orchestrator, public-input verifier and remote-runtime/SQL algorithms are exact bytes after the explicit 015→017 aliases. Original Android source77/AppRouter, P-256/JCS, 30000 ms timeout, capture minimum 24 seconds and native consumer minimum 23 seconds remain unchanged.

Six is a UI wait maximum, not permission to consume an expired margin. Capture at 23999999 us remaining fails at unchanged build_packet before consumer invocation. The native consumer still accepts the exact 23000000 us boundary and rejects 22999999 us. No additional 24-second consumer handoff constraint is introduced.

```sh
python3.10 -B docs/协作开发/主框架/证据/M6/B4-server-rewrite-017/local_operator.py
python3.10 -B docs/协作开发/主框架/证据/M6/B4-server-rewrite-017/closed_contract.py
python3.10 -B docs/协作开发/主框架/证据/M6/B4-server-rewrite-017/source77.py
```

These local defaults render closed plans and exact root schemas. Root must independently review fresh source30 and all future inputs. No old gate, known host, consumed marker, actual output or provenance was copied; no device, network, deployment, SQL, real frame or lifecycle action occurred. Old 013/015 source and failed attempts remain immutable. Evidence and raw local validation are in `../independent/B4-capture-wait-014017/`.
