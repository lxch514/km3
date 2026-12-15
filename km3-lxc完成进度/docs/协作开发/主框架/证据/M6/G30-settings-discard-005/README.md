# Unsaved settings discard

Default local check: `python3 discard.py`. It reads pinned local artifacts and performs no device calls. Execution remains closed until an independently reviewed fresh root gate. It navigates Status then Settings and verifies all eight original values; it performs no Back, Save, edit, signing or install.

After independent acceptance, entry point: `python3 discard.py --execute --gate /absolute/path/to/fresh-root-gate.json --attempt discard-005`. Gate fields: schema `km3-g30-settings-discard-005-root-gate-v1`, operation `discard-unsaved-settings-via-status-settings`, exact `tool_sha256`, `plan_sha256`, `pins` mapping matching source, fresh numeric `issued_epoch`, true `exclusive_adb_window`, `original_settings_proof` and `no_save_sign_send_since_edit`, plus numeric `max_navigation_taps: 2`, `max_content_scrolls: 12`, `max_adb_calls: 90`, `save_count: 0`, `sign_count: 0`, `edit_count: 0`, `install_count: 0`, `max_back: 0`, `max_ime_queries: 1`. Age limit is 360 seconds.

The permanent `discard.used` marker and exclusive output directory prohibit retries; the existing phase lock and hold apply. No raw UI or process output is retained. A successful receipt identifies only validated original public values. Scroll counts derive from actual command events even on failure.
