use std::env;
use std::path::{Path, PathBuf};
use std::time::{SystemTime, UNIX_EPOCH};

#[repr(C)]
struct SystemTimeLocal {
    year: u16,
    month: u16,
    day_of_week: u16,
    day: u16,
    hour: u16,
    minute: u16,
    second: u16,
    milliseconds: u16,
}

#[link(name = "kernel32")]
extern "system" {
    fn GetLocalTime(lp_system_time: *mut SystemTimeLocal);
}

pub fn appdata() -> PathBuf {
    env::var_os("APPDATA")
        .map(PathBuf::from)
        .unwrap_or_else(|| PathBuf::from("."))
}

pub fn localappdata() -> PathBuf {
    env::var_os("LOCALAPPDATA")
        .map(PathBuf::from)
        .unwrap_or_else(appdata)
}

/// 管理器数据目录：%APPDATA%\WebsiteBlocker\manager
pub fn manager_home() -> PathBuf {
    appdata().join("WebsiteBlocker").join("manager")
}

/// 后端定位文件：%APPDATA%\WebsiteBlocker\Find back.txt
pub fn find_back_path() -> PathBuf {
    appdata().join("WebsiteBlocker").join("Find back.txt")
}

/// C++ 管理器使用的后端注册信息
pub fn backend_ini_path() -> PathBuf {
    manager_home().join("backend.ini")
}

/// 包安装根目录：%LOCALAPPDATA%\WebsiteBlocker\manager\packages
pub fn install_base() -> PathBuf {
    localappdata()
        .join("WebsiteBlocker")
        .join("manager")
        .join("packages")
}

/// Rust 包管理器自身状态
pub fn state_path() -> PathBuf {
    manager_home().join("installed.json")
}

pub fn now_string() -> String {
    let mut st = SystemTimeLocal {
        year: 0,
        month: 0,
        day_of_week: 0,
        day: 0,
        hour: 0,
        minute: 0,
        second: 0,
        milliseconds: 0,
    };
    unsafe { GetLocalTime(&mut st) };
    format!(
        "{:04}-{:02}-{:02} {:02}:{:02}:{:02}",
        st.year, st.month, st.day, st.hour, st.minute, st.second
    )
}

pub fn unix_secs() -> u64 {
    SystemTime::now()
        .duration_since(UNIX_EPOCH)
        .map(|d| d.as_secs())
        .unwrap_or(0)
}

pub fn sanitize_name(name: &str) -> String {
    let cleaned: String = name
        .chars()
        .map(|c| {
            if c.is_ascii_alphanumeric() || c == '-' || c == '_' || c == '.' {
                c
            } else {
                '_'
            }
        })
        .collect();
    if cleaned.is_empty() {
        "package".to_string()
    } else {
        cleaned
    }
}

pub fn path_string(path: &Path) -> String {
    path.to_string_lossy().into_owned()
}

/// 规范化路径字符串，便于比较（统一分隔符与大小写）
pub fn normalize_path_text(text: &str) -> String {
    text.trim()
        .trim_matches('"')
        .replace('/', "\\")
        .to_ascii_lowercase()
}
