# Security v1 shared fixtures

`security-v1.json` is the single file actually loaded by both C++ `test_security` and Kotlin
`CommandSecurityTest`. Android Gradle adds this directory as JVM test resources; no fixture copy is
maintained. CMake supplies `KM3_SECURITY_VECTORS_PATH` as an absolute source path.

Scope: the complete nine-field command signing schema, with string params, numeric priority/timeout,
RFC3339 string timestamp, and decimal **string** uint64 sequence. This is a restricted RFC8785 JCS
implementation, not an arbitrary-JSON canonicalizer. All legal schema values are covered by the API;
unsupported arrays, literals, arbitrary floating-point fields and additional fields are rejected.
The only JSON numbers are positive integers <= uint32, exactly representable in binary64; alternate
JSON number spellings are parsed using binary64 as required by JCS, then serialized as decimal
integers. No Unicode normalization is performed. Supplementary-plane keys sort by UTF-16 code units.

The canonical expectations were independently generated using a Python UTF-16 key comparator and
JSON string encoding. Fixed P-256 verification signatures were generated offline with cryptography
and SHA256; tests never compare freshly generated ECDSA signatures. Fixture P-256 private scalar is
**1**, Ed25519 seed is **00..1f**. These deliberately public fixtures have no field authorization.
Do not provision fixture keys on any device. No board/G30 private key was accessed or copied.
The Ed25519 input and signature are fixed known answers and include original UTF-8 timestamp bytes.

The existing 10-byte frame golden vectors remain authoritative in the two files named by
`frame_golden_sources`. Security fixtures do not reinterpret or regenerate the framing contract.
