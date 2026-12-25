fn main() {
    println!("cargo:rerun-if-changed=native/sampler.c");
    println!("cargo:rerun-if-changed=native/sampler.h");

    let target = std::env::var("TARGET").unwrap_or_default();
    let mut build = cc::Build::new();
    build
        .file("native/sampler.c")
        .std("c11")
        .warnings(true)
        .extra_warnings(true)
        .warnings_into_errors(true);

    if target.contains("apple") {
        println!("cargo:rustc-link-lib=framework=IOKit");
        println!("cargo:rustc-link-lib=framework=CoreFoundation");
    }

    build.compile("m4_sampler");
}
