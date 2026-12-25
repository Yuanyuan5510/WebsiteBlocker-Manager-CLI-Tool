use crate::archive;
use crate::github;
use crate::http;
use crate::manifest::{self, PackageDef};
use crate::mirror;
use crate::util;
use serde::{Deserialize, Serialize};
use std::fs;
use std::path::{Path, PathBuf};

const BACKEND_APP_URL: &str = "http://127.0.0.1:16411/api/v1/app";

#[derive(Debug, Serialize, Deserialize, Default)]
pub struct Registry {
    #[serde(default)]
    pub packages: Vec<Installed>,
}

#[derive(Debug, Serialize, Deserialize, Clone)]
pub struct Installed {
    pub name: String,
    pub version: String,
    #[serde(default)]
    pub kind: String,
    pub install_dir: String,
    #[serde(default)]
    pub entry_path: String,
    pub installed_at: String,
    #[serde(default)]
    pub url: String,
}

#[derive(Debug, Clone, Default)]
pub struct Options {
    pub manifest: Option<String>,
    pub url: Option<String>,
    pub version: Option<String>,
    pub kind: Option<String>,
    pub entry: Option<String>,
    pub sha256: Option<String>,
    pub force: bool,
    /// 使用 beta（预览版）通道
    pub beta: bool,
    /// 下载线路：auto / cn / direct
    pub mirror: Option<String>,
}

fn eq_name(a: &str, b: &str) -> bool {
    a.eq_ignore_ascii_case(b)
}

/// 刚下载解压的文件常被安全软件短暂扫描占用，删除失败时重试几次
fn remove_dir_all_retry(path: &Path) -> std::io::Result<()> {
    let mut last: Option<std::io::Error> = None;
    for _ in 0..3 {
        match fs::remove_dir_all(path) {
            Ok(()) => return Ok(()),
            Err(error) if error.kind() == std::io::ErrorKind::NotFound => return Ok(()),
            Err(error) => {
                last = Some(error);
                std::thread::sleep(std::time::Duration::from_millis(300));
            }
        }
    }
    Err(last.unwrap())
}

fn rename_retry(from: &Path, to: &Path) -> std::io::Result<()> {
    let mut last: Option<std::io::Error> = None;
    for _ in 0..3 {
        match fs::rename(from, to) {
            Ok(()) => return Ok(()),
            Err(error) => {
                last = Some(error);
                std::thread::sleep(std::time::Duration::from_millis(300));
            }
        }
    }
    Err(last.unwrap())
}

fn load_registry() -> Result<Registry, String> {
    let path = util::state_path();
    if !path.exists() {
        return Ok(Registry::default());
    }
    let text = fs::read_to_string(&path)
        .map_err(|e| format!("读取包状态失败（{}）: {e}", path.display()))?;
    if text.trim().is_empty() {
        return Ok(Registry::default());
    }
    serde_json::from_str(&text).map_err(|e| format!("解析包状态失败: {e}"))
}

fn save_registry(registry: &Registry) -> Result<(), String> {
    let path = util::state_path();
    if let Some(parent) = path.parent() {
        fs::create_dir_all(parent).map_err(|e| format!("创建状态目录失败: {e}"))?;
    }
    let text =
        serde_json::to_string_pretty(registry).map_err(|e| format!("序列化包状态失败: {e}"))?;
    fs::write(&path, text).map_err(|e| format!("写入包状态失败: {e}"))
}

fn backend_running() -> bool {
    http::get_small(BACKEND_APP_URL, 64 * 1024, 800).is_ok()
}

fn read_backend_ini_value(key: &str) -> Option<String> {
    let text = fs::read_to_string(util::backend_ini_path()).ok()?;
    for line in text.lines() {
        let line = line.trim();
        if line.is_empty() || line.starts_with('[') {
            continue;
        }
        if let Some(eq) = line.find('=') {
            if line[..eq].trim().eq_ignore_ascii_case(key) {
                let value = line[eq + 1..].trim();
                if !value.is_empty() {
                    return Some(value.to_string());
                }
            }
        }
    }
    None
}

/// 通过 Find back.txt 发现的外部安装后端（非 pkgmgr 安装）
fn external_backend() -> Option<(PathBuf, String)> {
    let text = fs::read_to_string(util::find_back_path()).ok()?;
    let first = text.lines().next()?.trim().trim_matches('"').to_string();
    if first.is_empty() {
        return None;
    }
    let path = PathBuf::from(&first);
    if !path.is_file() {
        return None;
    }

    let version = read_backend_ini_value("version")
        .or_else(|| {
            let data = http::get_small(BACKEND_APP_URL, 64 * 1024, 800).ok()?;
            let value: serde_json::Value = serde_json::from_slice(&data).ok()?;
            value
                .get("version")
                .and_then(|v| v.as_str())
                .map(|v| v.to_string())
        })
        .unwrap_or_else(|| "未知".to_string());

    Some((path, version))
}

fn install_record_valid(package: &Installed) -> bool {
    let dir_ok = Path::new(&package.install_dir).exists();
    let entry_ok = package.entry_path.is_empty() || Path::new(&package.entry_path).is_file();
    dir_ok && entry_ok
}

/// 通过 GitHub Releases API 解析后端：默认最新稳定版，`--beta` 取预览版
fn resolve_backend_from_github(options: &Options) -> Result<PackageDef, String> {
    let resolved = github::resolve(
        github::DEFAULT_REPO,
        options.version.as_deref(),
        options.beta,
    )?;
    println!(
        "后端发布 : {}（{}）",
        resolved.tag,
        if resolved.prerelease {
            "预览版 beta"
        } else {
            "稳定版"
        }
    );
    println!(
        "使用资产 : {}（{} MB）",
        resolved.asset_name,
        resolved.size / (1024 * 1024)
    );

    Ok(PackageDef {
        name: "backend".to_string(),
        version: resolved.version,
        kind: "zip".to_string(),
        url: resolved.source_url,
        sha256: resolved.sha256,
        entry: "WebsiteBlockerBackend.exe".to_string(),
        description: format!(
            "WebsiteBlocker 后端 {}（{}）",
            resolved.tag, resolved.asset_name
        ),
        size: resolved.size,
    })
}

fn resolve_definition(name: &str, options: &Options) -> Result<PackageDef, String> {
    let mut definition: Option<PackageDef> = None;

    // 后端优先走 GitHub Releases API（稳定版 / beta 预览版）
    if eq_name(name, "backend") && options.url.is_none() {
        match resolve_backend_from_github(options) {
            Ok(resolved) => definition = Some(resolved),
            Err(error) => {
                eprintln!("警告: GitHub Releases 解析失败（{error}），尝试使用清单");
            }
        }
    }

    if definition.is_none() {
        let source = manifest::resolve_source(options.manifest.as_deref());
        let loaded = manifest::load(&source);

        let found = match &loaded {
            Ok(manifest) => manifest
                .packages
                .iter()
                .find(|p| eq_name(&p.name, name))
                .cloned(),
            Err(_) => None,
        };

        if found.is_none() && options.url.is_none() {
            return match loaded {
                Ok(_) => Err(format!("清单中未找到包: {name}")),
                Err(error) => Err(error),
            };
        }
        definition = found;
    }

    let mut definition = definition.unwrap_or_else(|| PackageDef {
        name: name.to_string(),
        version: options
            .version
            .clone()
            .unwrap_or_else(|| "unknown".to_string()),
        kind: String::new(),
        url: String::new(),
        sha256: String::new(),
        entry: String::new(),
        description: String::new(),
        size: 0,
    });

    if let Some(version) = &options.version {
        definition.version = version.clone();
    }
    if let Some(url) = &options.url {
        definition.url = url.clone();
    }
    if let Some(kind) = &options.kind {
        definition.kind = kind.clone();
    }
    if let Some(entry) = &options.entry {
        definition.entry = entry.clone();
    }
    if let Some(sha256) = &options.sha256 {
        definition.sha256 = sha256.clone();
    }

    if definition.url.trim().is_empty() {
        return Err(format!(
            "包 {name} 没有下载地址（清单缺少 url，且未指定 --url）"
        ));
    }
    if definition.kind.trim().is_empty() {
        definition.kind = if definition.url.to_ascii_lowercase().ends_with(".zip") {
            "zip".to_string()
        } else {
            "file".to_string()
        };
    }
    if eq_name(name, "backend") && definition.entry.trim().is_empty() {
        definition.entry = "WebsiteBlockerBackend.exe".to_string();
    }
    Ok(definition)
}

fn walk_files(dir: &Path, output: &mut Vec<PathBuf>) {
    let Ok(entries) = fs::read_dir(dir) else {
        return;
    };
    for entry in entries.flatten() {
        let path = entry.path();
        if path.is_dir() {
            walk_files(&path, output);
        } else if path.is_file() {
            output.push(path);
        }
    }
}

fn locate_entry(staging: &Path, entry_name: &str) -> Result<Option<PathBuf>, String> {
    let mut files = Vec::new();
    walk_files(staging, &mut files);

    let name = entry_name.trim();
    if !name.is_empty() {
        let direct = staging.join(name);
        if direct.is_file() {
            return Ok(Some(PathBuf::from(name)));
        }
        let target = Path::new(name)
            .file_name()
            .map(|n| n.to_string_lossy().to_ascii_lowercase());
        if let Some(target) = target {
            for file in &files {
                let file_name = file
                    .file_name()
                    .map(|n| n.to_string_lossy().to_ascii_lowercase());
                if file_name.as_deref() == Some(target.as_str()) {
                    if let Ok(relative) = file.strip_prefix(staging) {
                        return Ok(Some(relative.to_path_buf()));
                    }
                }
            }
        }
    }

    for file in &files {
        if file
            .extension()
            .map(|ext| ext.eq_ignore_ascii_case("exe"))
            .unwrap_or(false)
        {
            if let Ok(relative) = file.strip_prefix(staging) {
                return Ok(Some(relative.to_path_buf()));
            }
        }
    }
    Ok(None)
}

fn write_find_back(entry: &Path) -> Result<(), String> {
    let path = util::find_back_path();
    if let Some(parent) = path.parent() {
        fs::create_dir_all(parent).map_err(|e| format!("创建定位文件目录失败: {e}"))?;
    }
    fs::write(&path, util::path_string(entry).as_bytes())
        .map_err(|e| format!("写入 Find back.txt 失败: {e}"))
}

fn update_backend_ini(entry: &Path) {
    let path = util::backend_ini_path();
    let mut entries: Vec<(String, String)> = Vec::new();
    if let Ok(text) = fs::read_to_string(&path) {
        for line in text.lines() {
            let line = line.trim();
            if line.is_empty()
                || line.starts_with('[')
                || line.starts_with('#')
                || line.starts_with(';')
            {
                continue;
            }
            if let Some(eq) = line.find('=') {
                entries.push((
                    line[..eq].trim().to_string(),
                    line[eq + 1..].trim().to_string(),
                ));
            }
        }
    }

    let registered = entries
        .iter()
        .find(|(key, _)| key == "registered_at")
        .map(|(_, value)| !value.is_empty())
        .unwrap_or(false);

    let mut set = |key: &str, value: String| {
        if let Some(pair) = entries.iter_mut().find(|(k, _)| k == key) {
            pair.1 = value;
        } else {
            entries.push((key.to_string(), value));
        }
    };

    set("exe_path", util::path_string(entry));
    set("app_path", String::new());
    set("version", String::new());
    set("bitness", "0".to_string());
    set("last_check", String::new());
    if !registered {
        set("registered_at", util::now_string());
    }

    let mut text = String::from("[backend]\n");
    for (key, value) in &entries {
        text.push_str(key);
        text.push('=');
        text.push_str(value);
        text.push('\n');
    }
    if let Some(parent) = path.parent() {
        let _ = fs::create_dir_all(parent);
    }
    if let Err(error) = fs::write(&path, text) {
        eprintln!("警告: 更新 backend.ini 失败: {error}");
    }
}

pub fn install(name: &str, options: &Options) -> Result<(), String> {
    let definition = resolve_definition(name, options)?;
    let mut registry = load_registry()?;

    if eq_name(name, "backend") && backend_running() {
        return Err("后端正在运行，请先执行 manager backend stop 后再安装/更新".to_string());
    }

    if !options.force {
        if let Some(existing) = registry.packages.iter().find(|p| eq_name(&p.name, name)) {
            if !install_record_valid(existing) {
                println!("检测到 {name} 的安装记录已失效，将重新安装");
            } else if existing.version == definition.version {
                println!(
                    "{name} 已安装版本 {}，无需重复安装（使用 --force 强制重装）",
                    definition.version
                );
                return Ok(());
            }
        }
    }

    println!(
        "准备安装 {} {}（{}）",
        definition.name,
        definition.version,
        if definition.kind == "zip" {
            "zip 压缩包"
        } else {
            "单文件"
        }
    );
    println!("  下载地址 : {}", definition.url);

    // 中国区优先走 GitHub 加速镜像，失败自动回退源地址
    let mirror_mode = mirror::resolve_mode(options.mirror.as_deref())?;
    let urls = mirror::candidate_urls(&definition.url, mirror_mode);
    if urls.len() > 1 {
        println!("  下载线路 : {}", mirror::describe(mirror_mode, urls.len()));
    }

    let temp = std::env::temp_dir().join(format!(
        "wbm_{}_{}.{}",
        util::sanitize_name(name),
        util::unix_secs(),
        if definition.kind == "zip" {
            "zip"
        } else {
            "bin"
        }
    ));

    let expected_size = if definition.size > 0 {
        Some(definition.size)
    } else {
        None
    };
    if let Err(error) = http::download_file(&urls, &temp, expected_size, true) {
        let _ = fs::remove_file(&temp);
        return Err(error);
    }

    if !definition.sha256.trim().is_empty() {
        println!("正在校验 SHA-256 ...");
        let actual = archive::sha256_file(&temp)?;
        if !actual.eq_ignore_ascii_case(definition.sha256.trim()) {
            let _ = fs::remove_file(&temp);
            return Err(format!(
                "SHA-256 不匹配：期望 {}，实际 {}",
                definition.sha256.trim(),
                actual
            ));
        }
        println!("  校验通过");
    }

    let base = util::install_base();
    fs::create_dir_all(&base).map_err(|e| format!("创建安装目录失败: {e}"))?;

    let staging = base.join(format!("{}.staging", util::sanitize_name(name)));
    let _ = fs::remove_dir_all(&staging);
    fs::create_dir_all(&staging).map_err(|e| format!("创建临时目录失败: {e}"))?;

    println!("正在解压/安装 ...");
    let extract_result = if definition.kind == "zip" {
        archive::extract_zip(&temp, &staging)
    } else {
        archive::copy_single_file(&temp, &staging, &definition.entry).map(|_| ())
    };
    let _ = fs::remove_file(&temp);
    if let Err(error) = extract_result {
        let _ = fs::remove_dir_all(&staging);
        return Err(error);
    }

    let entry_relative = locate_entry(&staging, &definition.entry)?;
    if eq_name(name, "backend") {
        let found = entry_relative
            .as_ref()
            .and_then(|p| p.file_name())
            .map(|n| n.to_string_lossy().to_ascii_lowercase());
        if found.as_deref() != Some("websiteblockerbackend.exe") {
            let _ = fs::remove_dir_all(&staging);
            return Err("安装包中未找到 WebsiteBlockerBackend.exe".to_string());
        }
    }

    let target = base.join(util::sanitize_name(name));
    let old = base.join(format!("{}.old", util::sanitize_name(name)));
    let _ = fs::remove_dir_all(&old);

    if target.exists() {
        rename_retry(&target, &old).map_err(|e| format!("无法替换旧版本（可能正在运行）: {e}"))?;
    }
    if let Err(error) = rename_retry(&staging, &target) {
        if old.exists() {
            let _ = rename_retry(&old, &target);
        }
        let _ = fs::remove_dir_all(&staging);
        return Err(format!("移动到安装目录失败: {error}"));
    }
    let _ = fs::remove_dir_all(&old);

    let entry_path = entry_relative
        .map(|relative| target.join(relative))
        .unwrap_or_default();

    if eq_name(name, "backend") && !entry_path.as_os_str().is_empty() {
        write_find_back(&entry_path)?;
        update_backend_ini(&entry_path);
    }

    let installed = Installed {
        name: name.to_string(),
        version: definition.version.clone(),
        kind: definition.kind.clone(),
        install_dir: util::path_string(&target),
        entry_path: util::path_string(&entry_path),
        installed_at: util::now_string(),
        url: definition.url.clone(),
    };
    registry.packages.retain(|p| !eq_name(&p.name, name));
    registry.packages.push(installed);
    save_registry(&registry)?;

    println!("安装完成: {name} {}", definition.version);
    if entry_path.as_os_str().is_empty() {
        println!("  安装目录 : {}", util::path_string(&target));
    } else {
        println!("  程序路径 : {}", util::path_string(&entry_path));
    }
    if eq_name(name, "backend") {
        println!("提示: 运行 \"manager backend activate\" 启动并读取后端信息");
    }
    Ok(())
}

pub fn uninstall(name: &str) -> Result<(), String> {
    let mut registry = load_registry()?;
    let Some(index) = registry
        .packages
        .iter()
        .position(|p| eq_name(&p.name, name))
    else {
        if eq_name(name, "backend") {
            if let Some((path, _)) = external_backend() {
                println!("backend 为外部安装，未纳入包管理，不会自动删除:");
                println!("  {}", util::path_string(&path));
                println!("如需卸载，请手动删除该程序及其目录");
                return Ok(());
            }
        }
        println!("未安装包: {name}");
        return Ok(());
    };

    if eq_name(name, "backend") && backend_running() {
        return Err("后端正在运行，请先执行 manager backend stop 后再卸载".to_string());
    }

    let installed = registry.packages[index].clone();
    let install_dir = PathBuf::from(&installed.install_dir);

    if install_dir.exists() {
        remove_dir_all_retry(&install_dir)
            .map_err(|e| format!("删除安装目录失败（可能正在运行）: {e}"))?;
    } else {
        println!("安装目录已不存在，仅清理失效记录");
    }

    if eq_name(name, "backend") {
        let find_back = util::find_back_path();
        if let Ok(text) = fs::read_to_string(&find_back) {
            let recorded = util::normalize_path_text(&text);
            let dir = util::normalize_path_text(&installed.install_dir);
            if recorded.starts_with(&dir) {
                let _ = fs::remove_file(&find_back);
            }
        }
        let _ = fs::remove_file(util::backend_ini_path());
    }

    registry.packages.remove(index);
    save_registry(&registry)?;
    println!("已卸载: {name} {}", installed.version);
    Ok(())
}

pub fn update(name: &str, options: &Options) -> Result<(), String> {
    let registry = load_registry()?;
    let installed = registry
        .packages
        .iter()
        .find(|p| eq_name(&p.name, name))
        .cloned();

    let mut invalid = false;
    let current_version = match &installed {
        Some(package) => {
            if !install_record_valid(package) {
                println!("检测到 {name} 的安装记录已失效，将重新安装");
                invalid = true;
            }
            package.version.clone()
        }
        None => {
            if eq_name(name, "backend") {
                match external_backend() {
                    Some((path, version)) => {
                        println!("检测到外部安装的 backend: {}", util::path_string(&path));
                        version
                    }
                    None => return Err(format!("{name} 尚未安装，请先执行 install")),
                }
            } else {
                return Err(format!("{name} 尚未安装，请先执行 install"));
            }
        }
    };

    let definition = resolve_definition(name, options)?;
    if !invalid && current_version == definition.version && !options.force {
        println!(
            "{name} 已是最新版本 {}（使用 --force 可强制更新）",
            definition.version
        );
        return Ok(());
    }

    if invalid {
        println!("将重新安装为 {}", definition.version);
    } else if installed.is_none() {
        println!("将接管外部安装并更新为 {}", definition.version);
    } else {
        println!("发现更新: {} -> {}", current_version, definition.version);
    }
    let mut forced = options.clone();
    forced.force = true;
    install(name, &forced)
}

pub fn list() -> Result<(), String> {
    let registry = load_registry()?;
    let mut printed = false;

    if !registry.packages.is_empty() {
        println!("已安装的包:");
        printed = true;
        for package in &registry.packages {
            let dir_exists = Path::new(&package.install_dir).exists();
            let entry_exists =
                package.entry_path.is_empty() || Path::new(&package.entry_path).is_file();
            let state = if !dir_exists {
                "失效（安装目录不存在）"
            } else if !entry_exists {
                "失效（程序文件缺失）"
            } else {
                "正常"
            };

            println!("  - {} {}  [{}]", package.name, package.version, state);
            println!("    安装目录 : {}", package.install_dir);
            if !package.entry_path.is_empty() {
                println!("    程序路径 : {}", package.entry_path);
            }
            println!("    安装时间 : {}", package.installed_at);

            if state != "正常" {
                println!(
                    "    处理     : 运行 \"manager package uninstall {}\" 清理记录，或重新 install",
                    package.name
                );
            } else if eq_name(&package.name, "backend") {
                let find_back = util::find_back_path();
                let registered = fs::read_to_string(&find_back)
                    .ok()
                    .map(|text| {
                        util::normalize_path_text(text.lines().next().unwrap_or(""))
                            == util::normalize_path_text(&package.entry_path)
                    })
                    .unwrap_or(false);
                if !registered {
                    println!("    注意     : Find back.txt 缺失或不一致，可重新 install 或运行 manager backend register");
                }
            }
        }
    }

    let managed_backend = registry
        .packages
        .iter()
        .any(|p| eq_name(&p.name, "backend"));
    if !managed_backend {
        if let Some((path, version)) = external_backend() {
            if !printed {
                println!("已安装的包:");
                printed = true;
            }
            println!("  - backend {}（外部安装，未纳入包管理）", version);
            println!("    程序路径 : {}", util::path_string(&path));
            println!("    说明     : 可用 \"manager backend install --force\" 接管");
        }
    }

    if !printed {
        println!("当前没有已安装的包");
    }
    Ok(())
}
