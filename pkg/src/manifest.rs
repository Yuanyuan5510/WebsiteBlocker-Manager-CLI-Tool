use serde::Deserialize;
use std::env;

pub const DEFAULT_MANIFEST: &str = "https://websiteblocker.wangstation.dpdns.org/packages.json";

#[derive(Debug, Clone, Deserialize)]
pub struct PackageDef {
    pub name: String,
    pub version: String,
    #[serde(default)]
    pub kind: String,
    #[serde(default)]
    pub url: String,
    #[serde(default)]
    pub sha256: String,
    #[serde(default)]
    pub entry: String,
    #[serde(default)]
    pub description: String,
    /// 资产大小（字节），用于多源下载跳过探测
    #[serde(default)]
    pub size: u64,
}

#[derive(Debug, Deserialize)]
pub struct Manifest {
    #[serde(default)]
    pub schema: u32,
    #[serde(default)]
    pub packages: Vec<PackageDef>,
}

/// 清单来源优先级：命令行 --manifest > 环境变量 > 默认地址
pub fn resolve_source(cli: Option<&str>) -> String {
    if let Some(value) = cli {
        if !value.trim().is_empty() {
            return value.trim().to_string();
        }
    }
    if let Ok(value) = env::var("WBM_PACKAGE_MANIFEST") {
        if !value.trim().is_empty() {
            return value.trim().to_string();
        }
    }
    DEFAULT_MANIFEST.to_string()
}

pub fn load(source: &str) -> Result<Manifest, String> {
    let text = if source.starts_with("http://") || source.starts_with("https://") {
        let data = crate::http::get_small(source, 2 * 1024 * 1024, 15_000)
            .map_err(|e| format!("获取清单失败: {e}"))?;
        String::from_utf8(data).map_err(|_| "清单不是有效的 UTF-8 文本".to_string())?
    } else {
        std::fs::read_to_string(source).map_err(|e| format!("读取清单失败（{source}）: {e}"))?
    };

    let manifest: Manifest =
        serde_json::from_str(&text).map_err(|e| format!("清单 JSON 解析失败: {e}"))?;
    if manifest.schema != 0 && manifest.schema != 1 {
        return Err(format!("不支持的清单版本: {}", manifest.schema));
    }
    if manifest.packages.is_empty() {
        return Err("清单中没有 packages 条目".to_string());
    }
    Ok(manifest)
}
