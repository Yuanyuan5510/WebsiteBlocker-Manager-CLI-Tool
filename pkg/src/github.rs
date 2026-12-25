use serde::Deserialize;

pub const DEFAULT_REPO: &str = "Yuanyuan5510/websiteblocker-backend";
const API_BASE: &str = "https://api.github.com";

#[derive(Debug, Clone, Deserialize)]
pub struct ReleaseAsset {
    pub name: String,
    #[serde(default)]
    pub browser_download_url: String,
    #[serde(default)]
    pub size: u64,
    #[serde(default)]
    pub digest: Option<String>,
}

#[derive(Debug, Clone, Deserialize)]
pub struct Release {
    pub tag_name: String,
    #[serde(default)]
    pub prerelease: bool,
    #[serde(default)]
    pub draft: bool,
    #[serde(default)]
    pub published_at: Option<String>,
    #[serde(default)]
    pub created_at: Option<String>,
    #[serde(default)]
    pub assets: Vec<ReleaseAsset>,
}

impl Release {
    pub fn channel(&self) -> &'static str {
        if self.prerelease {
            "beta"
        } else {
            "stable"
        }
    }

    fn timestamp(&self) -> &str {
        self.published_at
            .as_deref()
            .or(self.created_at.as_deref())
            .unwrap_or("")
    }

    pub fn version(&self) -> String {
        normalize_version(&self.tag_name)
    }
}

pub fn normalize_version(tag: &str) -> String {
    let text = tag.trim();
    text.strip_prefix('v')
        .or_else(|| text.strip_prefix('V'))
        .unwrap_or(text)
        .to_string()
}

/// 通过 GitHub API 拉取 Release 列表（按发布时间倒序）
pub fn fetch(repo: &str) -> Result<Vec<Release>, String> {
    let url = format!("{API_BASE}/repos/{repo}/releases?per_page=50");
    let data = crate::http::get_github_json(&url, 4 * 1024 * 1024, 20_000)?;
    let mut releases: Vec<Release> =
        serde_json::from_slice(&data).map_err(|e| format!("解析 GitHub Releases 失败: {e}"))?;
    releases.sort_by(|a, b| b.timestamp().cmp(a.timestamp()));
    Ok(releases)
}

/// 选择目标 Release：显式版本优先，否则取 beta 通道最新预览版 / 最新稳定版
pub fn pick<'a>(
    releases: &'a [Release],
    want_version: Option<&str>,
    beta: bool,
) -> Result<&'a Release, String> {
    let visible: Vec<&Release> = releases.iter().filter(|r| !r.draft).collect();
    if visible.is_empty() {
        return Err("该仓库没有可用的 Release".to_string());
    }

    if let Some(want) = want_version {
        let want = normalize_version(want);
        return visible
            .iter()
            .copied()
            .find(|r| normalize_version(&r.tag_name).eq_ignore_ascii_case(&want))
            .ok_or_else(|| format!("未找到版本为 {want} 的 Release"));
    }

    if beta {
        if let Some(found) = visible.iter().copied().find(|r| r.prerelease) {
            return Ok(found);
        }
        eprintln!("提示: 该仓库暂无 beta 预览版，回退到最新稳定版");
    }

    visible
        .into_iter()
        .find(|r| !r.prerelease)
        .ok_or_else(|| "该仓库没有稳定版 Release（可使用 --beta 获取预览版）".to_string())
}

/// 选择资产：优先匹配当前架构的 win-x64 / win-x86 压缩包
pub fn pick_asset(release: &Release) -> Result<&ReleaseAsset, String> {
    let arch = if cfg!(target_pointer_width = "64") {
        "x64"
    } else {
        "x86"
    };
    let zips: Vec<&ReleaseAsset> = release
        .assets
        .iter()
        .filter(|asset| {
            !asset.browser_download_url.is_empty()
                && asset.name.to_ascii_lowercase().ends_with(".zip")
        })
        .collect();
    if zips.is_empty() {
        return Err(format!("Release {} 中没有 .zip 资产", release.tag_name));
    }

    let lower = |asset: &ReleaseAsset| asset.name.to_ascii_lowercase();
    let arch_hit = |asset: &ReleaseAsset| lower(asset).contains(arch);

    zips.iter()
        .copied()
        .find(|a| arch_hit(a) && lower(a).contains("backend"))
        .or_else(|| zips.iter().copied().find(|a| arch_hit(a)))
        .or_else(|| zips.iter().copied().find(|a| lower(a).contains("backend")))
        .or_else(|| zips.first().copied())
        .ok_or_else(|| "没有可用的下载资产".to_string())
}

/// GitHub 资产 digest（sha256:...）取出十六进制部分
pub fn asset_sha256(asset: &ReleaseAsset) -> String {
    if let Some(digest) = &asset.digest {
        let lower = digest.trim().to_ascii_lowercase();
        if let Some(hex) = lower.strip_prefix("sha256:") {
            return hex.trim().to_string();
        }
    }
    String::new()
}

pub struct ResolvedRelease {
    pub tag: String,
    pub version: String,
    pub prerelease: bool,
    pub asset_name: String,
    pub source_url: String,
    pub size: u64,
    pub sha256: String,
}

/// 供包管理器直接使用的“仓库 → 最新目标版本”解析结果
pub fn resolve(
    repo: &str,
    want_version: Option<&str>,
    beta: bool,
) -> Result<ResolvedRelease, String> {
    let releases = fetch(repo)?;
    let release = pick(&releases, want_version, beta)?;
    let asset = pick_asset(release)?;
    Ok(ResolvedRelease {
        tag: release.tag_name.clone(),
        version: release.version(),
        prerelease: release.prerelease,
        asset_name: asset.name.clone(),
        source_url: asset.browser_download_url.clone(),
        size: asset.size,
        sha256: asset_sha256(asset),
    })
}
