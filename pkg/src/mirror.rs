use std::env;

/// 中国加速镜像前缀，格式：<前缀>/github/<完整 GitHub 链接>
const MIRROR_PREFIXES: [&str; 2] = ["https://eo.gh-proxy.cn", "https://gh.gh-proxy.cn"];

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum MirrorMode {
    /// 依据系统时区/语言自动判断
    Auto,
    /// 强制使用镜像（镜像优先，失败回退源地址）
    China,
    /// 仅使用源地址
    Direct,
}

/// 命令行 --mirror > 环境变量 WBM_MIRROR > auto
pub fn resolve_mode(cli: Option<&str>) -> Result<MirrorMode, String> {
    let value = cli
        .map(|text| text.trim().to_string())
        .filter(|text| !text.is_empty())
        .or_else(|| {
            env::var("WBM_MIRROR")
                .ok()
                .filter(|text| !text.trim().is_empty())
        });

    let Some(value) = value else {
        return Ok(MirrorMode::Auto);
    };
    match value.trim().to_ascii_lowercase().as_str() {
        "auto" => Ok(MirrorMode::Auto),
        "cn" | "china" | "mirror" => Ok(MirrorMode::China),
        "direct" | "off" | "none" | "source" => Ok(MirrorMode::Direct),
        other => Err(format!(
            "未知的 --mirror 取值: {other}（可选 auto / cn / direct）"
        )),
    }
}

/// 生成候选下载地址：中国区按镜像 1 → 镜像 2 → 源地址依次回退
pub fn candidate_urls(source: &str, mode: MirrorMode) -> Vec<String> {
    let source = source.trim();
    if source.is_empty() {
        return Vec::new();
    }

    let is_github =
        source.starts_with("https://github.com/") || source.starts_with("http://github.com/");
    let use_mirror = match mode {
        MirrorMode::Direct => false,
        MirrorMode::China => true,
        MirrorMode::Auto => is_china_region(),
    };

    if !use_mirror || !is_github {
        return vec![source.to_string()];
    }

    let mut urls = Vec::with_capacity(MIRROR_PREFIXES.len() + 1);
    for prefix in MIRROR_PREFIXES {
        urls.push(format!("{prefix}/github/{source}"));
    }
    urls.push(source.to_string());
    urls
}

pub fn describe(mode: MirrorMode, url_count: usize) -> String {
    match mode {
        MirrorMode::Direct => "源地址".to_string(),
        MirrorMode::China => format!("中国镜像（{url_count} 条线路，失败自动回退）"),
        MirrorMode::Auto => {
            if url_count > 1 {
                format!("自动识别为中国区，镜像优先（{url_count} 条线路）")
            } else {
                "自动识别为非中国区，直接使用源地址".to_string()
            }
        }
    }
}

#[repr(C)]
struct SystemTime {
    year: u16,
    month: u16,
    day_of_week: u16,
    day: u16,
    hour: u16,
    minute: u16,
    second: u16,
    milliseconds: u16,
}

#[repr(C)]
struct TimeZoneInformation {
    bias: i32,
    standard_name: [u16; 32],
    standard_date: SystemTime,
    standard_bias: i32,
    daylight_name: [u16; 32],
    daylight_date: SystemTime,
    daylight_bias: i32,
}

#[link(name = "kernel32")]
extern "system" {
    fn GetTimeZoneInformation(info: *mut TimeZoneInformation) -> u32;
    fn GetUserDefaultUILanguage() -> u16;
}

/// 粗略判断是否位于中国大陆网络：
/// 1. 时区偏置为 UTC+8；
/// 2. 或系统默认语言为中文（简体/繁体）。
fn is_china_region() -> bool {
    let mut info = TimeZoneInformation {
        bias: 0,
        standard_name: [0; 32],
        standard_date: SystemTime {
            year: 0,
            month: 0,
            day_of_week: 0,
            day: 0,
            hour: 0,
            minute: 0,
            second: 0,
            milliseconds: 0,
        },
        standard_bias: 0,
        daylight_name: [0; 32],
        daylight_date: SystemTime {
            year: 0,
            month: 0,
            day_of_week: 0,
            day: 0,
            hour: 0,
            minute: 0,
            second: 0,
            milliseconds: 0,
        },
        daylight_bias: 0,
    };
    // Bias 为 UTC 以西的分钟数，UTC+8 => -480
    let utc8 = unsafe { GetTimeZoneInformation(&mut info) } != u32::MAX && info.bias == -480;

    // LANGID 主语言 ID：0x04 为中文
    let chinese = unsafe { GetUserDefaultUILanguage() } & 0x03FF == 0x0004;

    utc8 || chinese
}
