//! Execute identical boundary cases in Rust, C and C++.
#![cfg(any(target_os = "linux", target_os = "macos"))]

use std::{
    fmt::Write,
    fs,
    mem::offset_of,
    path::{Path, PathBuf},
    process::Command,
};
use umeshu_guest::*;

const ROOT: &str = env!("CARGO_MANIFEST_DIR");

#[test]
fn layout_and_wine_mirror() {
    assert_eq!(size_of::<GuestLayoutV1>(), 72);
    assert_eq!(ABI_VERSION, 1);
    assert_eq!(SUBPAGE_ABI, 0x1_0001);
    assert_eq!(SUBPAGE64_ABI, 0x1_0002);
    assert_eq!(SUBPAGE64_FLAT_ABI, 0x1_0003);
    assert_eq!((SUBPAGE64_WRITE, SUBPAGE64_TAIL), (256, 512));
    assert_eq!(size_of::<GuestSubpagesV1>(), 40);
    let subpages = [
        offset_of!(GuestSubpagesV1, abi_version),
        offset_of!(GuestSubpagesV1, struct_size),
        offset_of!(GuestSubpagesV1, instance_id),
        offset_of!(GuestSubpagesV1, generation),
        offset_of!(GuestSubpagesV1, protections),
        offset_of!(GuestSubpagesV1, fault_base),
    ];
    assert_eq!(subpages, [0, 4, 8, 16, 24, 32]);
    let fields = [
        offset_of!(GuestLayoutV1, abi_version),
        offset_of!(GuestLayoutV1, struct_size),
        offset_of!(GuestLayoutV1, instance_id),
        offset_of!(GuestLayoutV1, generation),
        offset_of!(GuestLayoutV1, base),
        offset_of!(GuestLayoutV1, guest_end),
        offset_of!(GuestLayoutV1, shared_data),
        offset_of!(GuestLayoutV1, guest_bits),
        offset_of!(GuestLayoutV1, guest32_mode),
        offset_of!(GuestLayoutV1, shared_data_mode),
        offset_of!(GuestLayoutV1, host_page_size),
        offset_of!(GuestLayoutV1, guest_page_size),
        offset_of!(GuestLayoutV1, allocation_granularity),
    ];
    assert_eq!(fields, [0, 4, 8, 16, 24, 32, 40, 48, 52, 56, 60, 64, 68]);
    let wine = Path::new(ROOT).join("../../upstream/wine");
    if wine.join("configure.ac").exists() {
        let mirror = fs::read_to_string(wine.join("include/umeshu_guest.h")).unwrap();
        assert_eq!(mirror, include_str!("../include/umeshu_guest.h"));
    }
}

fn profile(name: &str) -> GuestLayoutV1 {
    let mut p = GuestLayoutV1 {
        abi_version: ABI_VERSION,
        struct_size: size_of::<GuestLayoutV1>() as u32,
        instance_id: 1,
        generation: 2,
        base: 0x10_0000_0000,
        guest_end: WINDOW_SIZE,
        shared_data: SHARED_ADDRESS,
        guest_bits: 32,
        guest32_mode: WINDOW,
        shared_data_mode: FIXED,
        host_page_size: 4096,
        guest_page_size: 4096,
        allocation_granularity: 65536,
    };
    match name {
        "window" => {}
        "identity" => {
            p.base = 0;
            p.guest32_mode = IDENTITY;
        }
        "small" => p.guest_end = 0x7fff_0000,
        "fixed" | "fixed16" | "high" => {
            p = profile("identity");
            p.guest_bits = 64;
            p.guest_end = 0x7fff_0000_0000;
            if name != "fixed" {
                p.host_page_size = 16384;
            }
            if name == "high" {
                p.shared_data_mode = RELOCATED;
                p.shared_data = 0x20_0000_0000;
            }
        }
        "alias" | "overlap" => {
            p.shared_data_mode = RELOCATED;
            p.shared_data = p.base
                + if name == "alias" {
                    SHARED_ADDRESS
                } else {
                    0x400000
                };
        }
        "old" => p.abi_version = 0,
        "short" => p.struct_size -= 1,
        "overflow" => p.base = u64::MAX - WINDOW_SIZE + 1,
        "wrap_s" => {
            p = profile("high");
            p.shared_data = u64::MAX - 65535;
        }
        "unaligned_s" => {
            p = profile("high");
            p.shared_data += 16384;
        }
        "bad_base" => p.base += 1,
        "bad_mode" => p.guest32_mode = IDENTITY,
        "bad_page" => p.host_page_size = 6144,
        "bad_size" => p.guest_end += 4096,
        "bad_id" => p.instance_id = 0,
        "bad_gen" => p.generation = 0,
        _ => panic!("Unknown profile {name}"),
    }
    p
}

fn evaluate(p: &GuestLayoutV1, op: &str, a: u64, n: u64) -> Result<(&'static str, u64), Error> {
    let g = GuestAddress(a);
    let result = match op {
        "decode" => p.decode_span32(g, n)?.0,
        "optional" => p.decode_optional32(g, n)?.map_or(0, |h| h.0),
        "encode" => p.encode_span32(HostAddress(a), n)?.into(),
        "limit" => p.translate_limit32(a)?.0,
        "instance" => {
            p.check_instance(a, n)?;
            0
        }
        "read" | "write" => {
            return Ok(match p.classify_shared_access(g, n, op == "write")? {
                Access::Ordinary(h) => ("ordinary", h.0),
                Access::SharedRead(h) => ("shared", h.0),
                Access::Crossing => ("crossing", 0),
                Access::WriteFault => ("write_fault", 0),
            });
        }
        _ => panic!("Unknown operation {op}"),
    };
    Ok(("ok", result))
}

fn vectors() -> String {
    let mut generated = String::new();
    for line in include_str!("vectors/addresses.txt")
        .lines()
        .filter(|s| !s.starts_with('#'))
    {
        let [name, op, address, length, outcome, value] = line
            .split_whitespace()
            .collect::<Vec<_>>()
            .try_into()
            .unwrap();
        let p = profile(name);
        let hex = |n: &str| u64::from_str_radix(n, 16).unwrap();
        let (a, n, v) = (hex(address), hex(length), hex(value));
        let expected = match outcome {
            "abi" => Err(Error::BadAbi),
            "layout" => Err(Error::BadLayout),
            "stale" => Err(Error::Stale),
            "empty" => Err(Error::Empty),
            "range" => Err(Error::OutOfRange),
            "overflow" => Err(Error::Overflow),
            _ => Ok((outcome, v)),
        };
        assert_eq!(evaluate(&p, op, a, n), expected, "{line}");
        let status = expected.err().map_or(0, |e| e as u32);
        let access = match outcome {
            "shared" => 1,
            "crossing" => 2,
            "write_fault" => 3,
            _ => 0,
        };
        let operation = match op {
            "read" => "read_page",
            "write" => "write_page",
            _ => op,
        };
        writeln!(generated,
            "{{{{{}, {}, {}ULL, {}ULL, {}ULL, {}ULL, {}ULL, {}, {}, {}, {}, {}, {}}}, {operation}, {a}ULL, {n}ULL, {status}, {access}, {v}ULL}},",
            p.abi_version, p.struct_size, p.instance_id, p.generation, p.base, p.guest_end,
            p.shared_data, p.guest_bits, p.guest32_mode, p.shared_data_mode, p.host_page_size,
            p.guest_page_size, p.allocation_granularity,
        ).unwrap();
    }
    generated
}

struct Scratch(PathBuf);
impl Scratch {
    fn new() -> Self {
        let dir = Command::new("mktemp").arg("-d").output().unwrap();
        assert!(dir.status.success());
        Self(PathBuf::from(String::from_utf8(dir.stdout).unwrap().trim()))
    }
}

impl Drop for Scratch {
    fn drop(&mut self) {
        fs::remove_dir_all(&self.0).unwrap();
    }
}

#[track_caller]
fn run(cmd: &mut Command) {
    let status = cmd.current_dir(ROOT).status().unwrap();
    assert!(status.success(), "{cmd:?} exited with {status}");
}

#[test]
fn c_cpp_rust_vectors() {
    let dir = Scratch::new();
    fs::write(dir.0.join("samples.inc"), vectors()).unwrap();
    for (compiler, language, standard) in [("cc", "c", "-std=c11"), ("c++", "c++", "-std=c++17")] {
        let options = [
            "-Wall",
            "-Wextra",
            "-Werror",
            "-Iinclude",
            "-x",
            language,
            standard,
        ];
        let exe = dir.0.join("contract");
        run(Command::new(compiler)
            .args(options)
            .arg("-I")
            .arg(&dir.0)
            .args(["tests/contract.c", "tests/layout.c", "-o"])
            .arg(&exe));
        run(&mut Command::new(exe));
        // Clang's freestanding mode needs no cross SDK, sysroot or target libraries.
        for target in [
            "i686-pc-windows-msvc",
            "aarch64-pc-windows-msvc",
            "arm64ec-pc-windows-msvc",
            "x86_64-pc-windows-msvc",
            "aarch64-linux-android",
            "arm64-apple-ios",
        ] {
            run(Command::new("clang").args(options).args([
                "-target",
                target,
                "-ffreestanding",
                "-isysroot",
                "/",
                "-fsyntax-only",
                "-Wpadded",
                "tests/layout.c",
            ]));
        }
    }
}

#[test]
#[cfg(target_pointer_width = "64")]
fn dual_window_reuse() {
    let dir = Scratch::new();
    for backend in ["DXMT", "DXVK"] {
        let exe = dir.0.join(backend);
        run(Command::new("c++")
            .args([
                "-std=c++17",
                "-Wall",
                "-Wextra",
                "-Werror",
                "-pthread",
                "-Iinclude",
            ])
            .arg(format!("-I../umeshu-{}/include", backend.to_lowercase()))
            .arg(format!("-DTEST_{backend}"))
            .args(["tests/instances.cpp", "-o"])
            .arg(&exe));
        println!("{backend} shader ABI");
        run(&mut Command::new(exe));
    }
}

#[test]
#[cfg(all(target_os = "macos", target_arch = "aarch64"))]
fn wow64_local_slots_and_remote_addresses() {
    let wine = Path::new(ROOT).join("../../upstream/wine");
    if !wine.join("configure.ac").exists() {
        return;
    }
    let dir = Scratch::new();
    let exe = dir.0.join("wow64");
    run(Command::new("clang")
        .args([
            "-std=gnu11",
            "-Os",
            "-fshort-wchar",
            "-ffunction-sections",
            "-Wl,-dead_strip",
            "-D_WIN64",
            "-D_WIN32",
            "-D__WINESRC__",
            "-DUMESHU_GUEST_EXPERIMENTAL=1",
            "-Wno-format",
            "-I",
        ])
        .arg(wine.join("include"))
        .arg("-I")
        .arg(wine.join("dlls/wow64"))
        .args(["tests/wow64.c", "-o"])
        .arg(&exe));
    run(&mut Command::new(exe));
}
