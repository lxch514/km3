# B4 public preparation 014 — unapproved V2 candidate

CLOSED local source clone of frozen013. No actual sign, gesture, bridge or device/network work is authorized here. Revision001 (the six-second-only candidate) is saved byte-exact under `../independent/B4-capture-wait-014017/revision001-before-deep-gesture/`, including its old source8/source30 freezes, all 464 tests and independent validation/lineage.

`capture_public_once` and direct `execute_once` keep keyword-only defaults `capture_seconds=5` and `export_profile=ui.EXPORT_LEGACY`. Exact integer capture bounds are 5 or6. LEGACY calls the original `export_swipe` unchanged, keeps original quarter-inset200ms endpoints, and produces exactly the old metadata keys/values. All original UI functions, `body_swipe`, `export_swipe` and preparation `GESTURE_ALGORITHM=MEASURED_BODY_QUARTER_INSETS_V1` remain unchanged.

The actual014 main entry explicitly selects `capture_seconds=6, export_profile=ui.EXPORT_DEEP`. The new fixed `SOURCE_BODY_TENTH_INSETS_200MS_V2` export helper uses the current proven normal body, existing source/header/witness/subset/IME guards plus explicit password/foreign UI checks, and exactly one swipe at x600 with height//10 insets and duration200ms. Current body488..1092 derives 1032→548. It makes no extra XML capture or tap. Its separate DEEP metadata records truthful profile, current bounds, actual argv and preparationV1; it does not relabel preparation geometryV2.

The measured late read-only failure found no complete export after the old quarter gesture; it does not prove a deeper gesture will reach it. This profile remains pending root calibration/review. Source hashes bind the literal actual profile and capture budget; no dynamic CLI override or new root payload field exists.

One sign tap, at most two post-sign trees and one source-verified gesture share the same bounded deadline. The first post-sign tree is always inspected. Signed timeout remains30000ms; capture requires >=24000000us remaining, and bridge rechecks >=24000000us immediately before SSH. Native consumer remains >=23000000us. No retry, re-sign, blind input, TTL relaxation or new actual envelope is supplied. Old013/015 failed attempts remain immutable and consumed.

Local-only check:

```sh
python3.10 -B docs/协作开发/主框架/证据/M6/independent/B4-capture-wait-014017/validate_local.py
```

Fresh actual inputs, settings/geometry, any forensic prior and root acceptance remain separate prerequisites. No hardware success is claimed.
