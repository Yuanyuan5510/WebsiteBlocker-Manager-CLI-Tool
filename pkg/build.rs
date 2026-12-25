// 为 pkgmgr.exe 嵌入 Windows 资源（图标 + 版本信息）
//
// 不依赖第三方 crate：
//   MSVC 工具链优先使用 rc.exe，GNU 工具链优先使用 windres，两者互为回退；
//   都找不到时只打印警告，不中断构建（此时 exe 不含资源）。
// 仓库中以 icon.ico.b64 文本保存图标，缺失 icon.ico 时在 OUT_DIR 内解码使用。

use std::env;
use std::fs;
use std::path::{Path, PathBuf};
use std::process::Command;

fn main() {
    println!("cargo:rerun-if-changed=build.rs");
    println!("cargo:rerun-if-changed=pkgmgr.rc");
    println!("cargo:rerun-if-changed=../icon.ico.b64");

    let manifest_dir =
        PathBuf::from(env::var("CARGO_MANIFEST_DIR").expect("缺少 CARGO_MANIFEST_DIR"));
    let out_dir = PathBuf::from(env::var("OUT_DIR").expect("缺少 OUT_DIR"));
    let rc_file = manifest_dir.join("pkgmgr.rc");

    if !rc_file.is_file() {
        println!("cargo:warning=未找到 pkgmgr.rc，跳过资源嵌入");
        return;
    }

    let icon = match resolve_icon(&manifest_dir, &out_dir) {
        Some(path) => path,
        None => {
            println!("cargo:warning=未找到可用的 icon.ico / icon.ico.b64，跳过资源嵌入");
            return;
        }
    };
    let icon_dir = icon
        .parent()
        .map(Path::to_path_buf)
        .unwrap_or_else(|| manifest_dir.clone());

    // 目标工具链决定优先顺序：MSVC 目标先试 rc.exe，GNU 目标先试 windres
    let msvc_target = env::var("CARGO_CFG_TARGET_ENV")
        .map(|v| v == "msvc")
        .unwrap_or(false);
    let compiled = if msvc_target {
        compile_with_rc(&rc_file, &manifest_dir, &icon_dir, &out_dir)
            .or_else(|| compile_with_windres(&rc_file, &manifest_dir, &icon_dir, &out_dir))
    } else {
        compile_with_windres(&rc_file, &manifest_dir, &icon_dir, &out_dir)
            .or_else(|| compile_with_rc(&rc_file, &manifest_dir, &icon_dir, &out_dir))
    };

    match compiled {
        Some(object) => println!("cargo:rustc-link-arg={}", object.display()),
        None => {
            println!("cargo:warning=未找到 rc.exe 或 windres，pkgmgr.exe 将不包含图标与版本信息")
        }
    }
}

/// 定位可用的图标：优先仓库根目录的 icon.ico，否则把 icon.ico.b64 解码到 OUT_DIR
fn resolve_icon(manifest_dir: &Path, out_dir: &Path) -> Option<PathBuf> {
    let root = manifest_dir.parent()?.to_path_buf();

    let direct = root.join("icon.ico");
    if is_valid_ico(&direct) {
        return Some(direct);
    }

    let encoded = fs::read_to_string(root.join("icon.ico.b64")).ok()?;
    let bytes = base64_decode(&encoded)?;
    if bytes.len() < 6 || bytes[0] != 0 || bytes[1] != 0 || bytes[2] != 1 || bytes[3] != 0 {
        return None;
    }

    let target = out_dir.join("icon.ico");
    fs::write(&target, &bytes).ok()?;
    Some(target)
}

fn is_valid_ico(path: &Path) -> bool {
    match fs::read(path) {
        Ok(bytes) => {
            bytes.len() >= 6 && bytes[0] == 0 && bytes[1] == 0 && bytes[2] == 1 && bytes[3] == 0
        }
        Err(_) => false,
    }
}

/// 最小 base64 解码（忽略换行与空白，遇到 '=' 结束）
fn base64_decode(text: &str) -> Option<Vec<u8>> {
    const TABLE: &[u8; 64] = b"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

    let mut lookup = [0xFFu8; 256];
    for (index, byte) in TABLE.iter().enumerate() {
        lookup[*byte as usize] = index as u8;
    }

    let mut buffer: u32 = 0;
    let mut bits: u32 = 0;
    let mut output = Vec::with_capacity(text.len() / 4 * 3);
    for byte in text.bytes() {
        if byte == b'=' {
            break;
        }
        let value = lookup[byte as usize];
        if value == 0xFF {
            continue;
        }
        buffer = (buffer << 6) | value as u32;
        bits += 6;
        if bits >= 8 {
            bits -= 8;
            output.push((buffer >> bits) as u8);
        }
    }
    Some(output)
}

/// 在 PATH 中查找可执行文件，返回第一个命中项
fn find_tool(candidates: &[&str]) -> Option<PathBuf> {
    for name in candidates {
        let output = match Command::new("where").arg(name).output() {
            Ok(output) => output,
            Err(_) => continue,
        };
        if !output.status.success() {
            continue;
        }
        let stdout = String::from_utf8_lossy(&output.stdout);
        if let Some(line) = stdout.lines().map(str::trim).find(|line| !line.is_empty()) {
            return Some(PathBuf::from(line));
        }
    }
    None
}

/// 使用 MSVC 资源编译器 rc.exe 编译为 .res，可直接交给 link.exe
fn compile_with_rc(
    rc_file: &Path,
    manifest_dir: &Path,
    icon_dir: &Path,
    out_dir: &Path,
) -> Option<PathBuf> {
    let tool = find_tool(&["rc.exe", "rc"])?;
    let res_file = out_dir.join("pkgmgr.res");
    let status = Command::new(&tool)
        .current_dir(manifest_dir)
        .arg("/nologo")
        .arg(format!("/I{}", icon_dir.display()))
        .arg(format!("/I{}", manifest_dir.display()))
        .arg(format!("/fo{}", res_file.display()))
        .arg(rc_file)
        .status()
        .unwrap_or_else(|error| panic!("执行 {} 失败: {error}", tool.display()));
    if !status.success() {
        panic!("rc.exe 编译 pkgmgr.rc 失败（退出码 {:?}）", status.code());
    }
    Some(res_file)
}

/// 使用 windres 编译为 COFF 目标文件，可交给 MinGW 或 MSVC 链接器
fn compile_with_windres(
    rc_file: &Path,
    manifest_dir: &Path,
    icon_dir: &Path,
    out_dir: &Path,
) -> Option<PathBuf> {
    let tool = find_tool(&["windres.exe", "windres", "llvm-windres.exe"])?;
    let object = out_dir.join("pkgmgr_res.o");
    let status = Command::new(&tool)
        .current_dir(manifest_dir)
        .arg("-I")
        .arg(icon_dir)
        .arg("-I")
        .arg(manifest_dir)
        .arg("-O")
        .arg("coff")
        .arg("-i")
        .arg(rc_file)
        .arg("-o")
        .arg(&object)
        .status()
        .unwrap_or_else(|error| panic!("执行 {} 失败: {error}", tool.display()));
    if !status.success() {
        panic!("windres 编译 pkgmgr.rc 失败（退出码 {:?}）", status.code());
    }
    Some(object)
}
