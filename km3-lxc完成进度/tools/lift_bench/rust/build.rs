// Bindings are checked in: no bindgen, Python, clang or native compiler at Cargo build time.
fn main() {
    let manifest = std::path::PathBuf::from(std::env::var_os("CARGO_MANIFEST_DIR").unwrap());
    let headers = manifest.join("../../../device/tools/lift_bench");
    for (name, expected) in [
        ("lift_bench_c.h", 6748349375127766210u64),
        ("multi_bench_c.h", 8853545207212355540u64),
        ("p65_tuning_c.h", 10269003258185007872u64),
        ("debug_policy_c.h", 6995000077906927856u64),
        ("b_motion_mode_c.h", 2368573547256392862u64),
        ("transport_handoff_c.h", 10234231681369972590u64),
    ] {
        let path = headers.join(name);
        println!("cargo:rerun-if-changed={}", path.display());
        if let Ok(bytes) = std::fs::read(&path) {
            let hash = bytes.iter().fold(14695981039346656037u64, |h, b| {
                (h ^ (*b as u64)).wrapping_mul(1099511628211)
            });
            assert_eq!(
                hash, expected,
                "frozen native header changed; regenerate and review Rust bindings"
            );
        }
    }
}
