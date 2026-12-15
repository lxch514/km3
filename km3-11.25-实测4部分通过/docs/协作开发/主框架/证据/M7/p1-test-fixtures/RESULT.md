# P1 offline test fixture closure

`python3 -m unittest discover -s tools/tests -v`: **305 tests, rc=0**, 18.442s unittest runtime. Raw output: `tools-python-attempt001.log`; command/return-code ledger: `attempts.json`. Earlier failures remain retained, including the parent's original `../p1-validation/tools-python.log`.

Seven affected test files preserve all 130 original test methods and all 494 original assertion AST expressions unchanged. Two tests and five assertions added; see `assertion-audit.json`. Whole before-files and SHA256 audit remain outside the repo at `~/km3-artifacts/M7/p1-test-fixtures-before/`.

`changed-files-sha256.json` lists all seven changed tests and seven new fixture/provenance files. Fixture content totals 14,621 bytes. Exact historical public parser sample/member/archive hashes are in `tools/tests/fixtures/provenance.json`; other site inputs are synthetic. No historical path was restored or filled with synthetic evidence. No production code, historical receipt/site/proof, archive, or security-hold file was edited by this task.

B5 creates a real ARM64 signer and source/build metadata in a private temporary root; all private roots were removed on completion (`/tmp/km3-b5-unit-*`: none). Test runtime needs the existing native/cross C++ compilers plus libsodium/OpenSSL development libraries; it does not need archived evidence, old site configurations, Android SDK paths, or prebuilt `/tmp` artifacts. No SSH, ADB, network, deployment, hardware, or git command was performed by this task.

Scope: local unit-test acceptance only. The external before-copy is intentionally retained for review; no other task staging remains.
