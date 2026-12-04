fn main() {
    // The engine's version, so leyline-qt --version can name what it links:
    // two shells of one version once carried different engines (2026-10-22).
    let manifest = std::fs::read_to_string("../Cargo.toml").expect("engine Cargo.toml");
    let engine = manifest
        .lines()
        .find_map(|line| line.strip_prefix("version = \"")?.strip_suffix('"'))
        .expect("engine version");
    println!("cargo:rustc-env=LEYLINE_ENGINE_VERSION={engine}");
    println!("cargo:rerun-if-changed=../Cargo.toml");
    cxx_build::bridge("src/lib.rs")
        .std("c++17")
        .flag_if_supported("-Wno-maybe-uninitialized")
        .compile("leyline-bridge");
    println!("cargo:rerun-if-changed=src/lib.rs");
}
