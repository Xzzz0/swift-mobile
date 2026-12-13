fn main() {
    println!("cargo:rerun-if-changed=build.rs");
    build_stretch();

    #[cfg(feature = "swift")]
    generate_swift_bridge();
}

/// signalsmith stretch, which moves tempo and key for the dsp chain, behind
/// the few c functions src/stretch.cpp gives it
fn build_stretch() {
    println!("cargo:rerun-if-changed=src/stretch.cpp");
    println!("cargo:rerun-if-changed=vendor/signalsmith-stretch");
    cc::Build::new()
        .cpp(true)
        .std("c++14")
        .file("src/stretch.cpp")
        .include("vendor/signalsmith-stretch")
        .opt_level(3)
        .warnings(false)
        .compile("swift_stretch");
}

/// writes the swift glue the xcode project compiles. only the apple apps need
/// it, so a linux build with the c abi alone leaves that directory alone.
#[cfg(feature = "swift")]
fn generate_swift_bridge() {
    use std::path::PathBuf;

    let bridge_files = ["src/swift_ffi.rs"];

    for bridge_file in bridge_files {
        println!("cargo:rerun-if-changed={bridge_file}");
    }

    let generated_directory = PathBuf::from("../Swiftify/Swiftify/Bridge/Generated");
    std::fs::create_dir_all(&generated_directory)
        .expect("failed to create the swift-bridge output directory");

    swift_bridge_build::parse_bridges(bridge_files)
        .write_all_concatenated(generated_directory, env!("CARGO_PKG_NAME"));
}
