# Offline tools test fixtures

These inputs are for local unit tests only. They do not authorize device access,
prove a deployment, or replace historical evidence. Tests use fake transports.
No site password, token, or private key is stored here.

- `account-site.json` and `g30-login-site.json` are synthetic schemas using
  `example.invalid`, a TEST-NET serial, fake APK/policy hashes and test user `zakiu`.
  The G30 test replaces its executable marker with the local Python executable
  solely for file/hash validation, and constructs current isolated source bindings.
  The account plan continues to hash the actual current server source.
- `b5-site.json` is synthetic, using TEST-NET/example.invalid endpoints and the
  public key from RFC 8032 Ed25519 test vector 1. No associated private key is
  included. B5 setup constructs synthetic preflight/build metadata in a private
  temporary root, copies the minimal current source bytes, and compiles the real
  signer for arm64 using `aarch64-linux-gnu-g++`, libsodium and OpenSSL. The ELF is
  never run. Production source, scope, ARM64 ELF, plan and inventory guards remain
  active. The separate native signer tests generate their own ephemeral keys.
  All generated data and binaries are deleted by test cleanup, including on setup
  failure. No pre-existing `/tmp` artifact or external evidence archive is needed
  at test runtime.
- `ethernet-commands.json` and `ethernet-routes.stdout` are exact public historical
  parser samples. Their historical addresses and identities are sample text,
  never transport defaults. `provenance.json` records the immutable archive/member
  and SHA256 checked during extraction. The archive SHA256 was checked against
  `docs/协作开发/主框架/证据/ARCHIVE-INDEX.md`; the member SHA256 values match that
  index. The tests read these small copies directly and check their hashes.

The BC negative proof/review tests construct their synthetic public dictionaries
in the test itself from the runner's public constants. A valid control is checked
before applying each negative case, so missing archived files cannot cause a
false positive. No historical binding, proof or review is recreated at its old
path. Original historical receipts and all security-hold files remain untouched.
