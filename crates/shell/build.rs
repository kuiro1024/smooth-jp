//! Gives the program its icon, its manifest and what Explorer says about it, and compiles `native/dots.cpp`.
use std::path::Path;
use std::process::Command;

fn main() {
    native();
    println!("cargo:rerun-if-changed=res");
    let mut r = winresource::WindowsResource::new();
    r.set_icon("res/smooth.ico")
        .set_manifest_file("res/smooth.manifest")
        .set("ProductName", "Smooth")
        .set("FileDescription", "Smooth")
        .set("CompanyName", "Smooth contributors")
        .set("OriginalFilename", "smooth.exe")
        .set("InternalName", "smooth")
        .set("LegalCopyright", "Smooth contributors, GPL-3.0");
    if let Err(e) = r.compile() {
        // The program works without it, for those who build without the resource compiler.
        println!("cargo:warning=no icon: {e}");
    }
}

/// With the compiler that comes with the linker Rust uses.
fn native() {
    println!("cargo:rerun-if-changed=native/dots.cpp");
    let var = |k: &str| std::env::var(k).unwrap_or_default();
    let vswhere = Path::new(&var("ProgramFiles(x86)")).join(r"Microsoft Visual Studio\Installer\vswhere.exe");
    let found = Command::new(vswhere).args(["-latest", "-products", "*", "-requires", "Microsoft.VisualStudio.Component.VC.Tools.x86.x64", "-property", "installationPath"]).output();
    let studio = found.map(|o| String::from_utf8_lossy(&o.stdout).trim().to_string()).unwrap_or_default();
    let (out, runtime) = (var("OUT_DIR"), if var("CARGO_CFG_TARGET_FEATURE").contains("crt-static") { "/MT" } else { "/MD" });
    // A file, because the environment of the first command is needed by the second.
    let script = Path::new(&out).join("native.cmd");
    let text = format!(
        "@chcp 65001 >nul\r\n@call \"{studio}\\VC\\Auxiliary\\Build\\vcvars64.bat\" >nul\r\n@cl /nologo /std:c++20 /O2 /EHsc /GR- /W3 /wd4244 /utf-8 {runtime} /D_CRT_SECURE_NO_WARNINGS /c native\\dots.cpp \"/Fo{out}\\dots.obj\"\r\n"
    );
    std::fs::write(&script, text).expect("cannot write the script for the C++ compiler");
    let done = Command::new("cmd").arg("/c").arg(&script).output().expect("cannot start the C++ compiler");
    assert!(done.status.success(), "native/dots.cpp: {}", String::from_utf8_lossy(&done.stdout));
    println!("cargo:rustc-link-arg={out}\\dots.obj");
    for lib in ["user32", "advapi32", "gdi32", "gdiplus", "dwmapi", "ole32", "oleaut32", "d3d11", "dcomp", "uuid", "delayimp"] {
        println!("cargo:rustc-link-arg={lib}.lib");
    }
    // Only the process with the buttons needs it.
    println!("cargo:rustc-link-arg=/DELAYLOAD:gdiplus.dll");
}
