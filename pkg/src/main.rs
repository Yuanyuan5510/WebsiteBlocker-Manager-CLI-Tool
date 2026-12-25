mod archive;
mod github;
mod http;
mod manifest;
mod mirror;
mod package;
mod util;

use std::collections::HashMap;
use std::path::Path;
use std::process::ExitCode;

const VERSION: &str = "0.0.1";
const FLAG_KEYS: &[&str] = &["force", "help", "quiet", "yes", "beta", "pre", "prerelease"];

fn main() -> ExitCode {
    let args: Vec<String> = std::env::args().skip(1).collect();
    match run(&args) {
        Ok(()) => ExitCode::SUCCESS,
        Err(error) => {
            eprintln!("错误: {error}");
            ExitCode::FAILURE
        }
    }
}

fn run(args: &[String]) -> Result<(), String> {
    if args.is_empty() {
        print_help();
        return Ok(());
    }

    match args[0].as_str() {
        "help" | "-h" | "--help" => {
            print_help();
            Ok(())
        }
        "version" | "-v" | "--version" => {
            println!("pkgmgr {VERSION}");
            Ok(())
        }
        "list" | "ls" => package::list(),
        "install" | "add" => {
            let (positional, options) = parse(&args[1..]);
            let name = positional
                .first()
                .ok_or_else(|| "缺少包名（用法: pkgmgr install <包名>）".to_string())?;
            package::install(name, &to_options(&options))
        }
        "uninstall" | "remove" | "rm" => {
            let (positional, _) = parse(&args[1..]);
            let name = positional
                .first()
                .ok_or_else(|| "缺少包名（用法: pkgmgr uninstall <包名>）".to_string())?;
            package::uninstall(name)
        }
        "update" | "upgrade" => {
            let (positional, options) = parse(&args[1..]);
            let name = positional
                .first()
                .ok_or_else(|| "缺少包名（用法: pkgmgr update <包名>）".to_string())?;
            package::update(name, &to_options(&options))
        }
        "download" | "fetch" => command_download(&args[1..]),
        "manifest" => command_manifest(&args[1..]),
        "releases" | "release-list" => command_releases(&args[1..]),
        other => {
            print_help();
            Err(format!("未知命令: {other}"))
        }
    }
}

fn parse(args: &[String]) -> (Vec<String>, HashMap<String, String>) {
    let mut positional = Vec::new();
    let mut options = HashMap::new();
    let mut index = 0;

    while index < args.len() {
        let arg = &args[index];
        if let Some(rest) = arg.strip_prefix("--") {
            if let Some(eq) = rest.find('=') {
                options.insert(rest[..eq].to_string(), rest[eq + 1..].to_string());
            } else if FLAG_KEYS.contains(&rest) {
                options.insert(rest.to_string(), "1".to_string());
            } else if index + 1 < args.len() && !args[index + 1].starts_with("--") {
                options.insert(rest.to_string(), args[index + 1].clone());
                index += 1;
            } else {
                options.insert(rest.to_string(), "1".to_string());
            }
        } else {
            positional.push(arg.clone());
        }
        index += 1;
    }

    (positional, options)
}

fn to_options(options: &HashMap<String, String>) -> package::Options {
    package::Options {
        manifest: options.get("manifest").cloned(),
        url: options.get("url").cloned(),
        version: options.get("version").cloned(),
        kind: options.get("kind").cloned(),
        entry: options.get("entry").cloned(),
        sha256: options.get("sha256").cloned(),
        force: options.contains_key("force"),
        beta: options.contains_key("beta")
            || options.contains_key("pre")
            || options.contains_key("prerelease"),
        mirror: options.get("mirror").cloned(),
    }
}

fn command_download(args: &[String]) -> Result<(), String> {
    let (positional, options) = parse(args);
    let url = positional
        .first()
        .ok_or_else(|| "缺少下载地址（用法: pkgmgr download <url> --out <文件>）".to_string())?;
    let output = options
        .get("out")
        .ok_or_else(|| "缺少 --out 参数".to_string())?;

    let mode = mirror::resolve_mode(options.get("mirror").map(|s| s.as_str()))?;
    let urls = mirror::candidate_urls(url, mode);
    println!("正在下载: {url}");
    if urls.len() > 1 {
        println!("  下载线路 : {}", mirror::describe(mode, urls.len()));
    }

    let bytes = http::download_file(&urls, Path::new(output), None, true)?;

    if let Some(expected) = options.get("sha256") {
        if !expected.trim().is_empty() {
            println!("正在校验 SHA-256 ...");
            let actual = archive::sha256_file(Path::new(output))?;
            if !actual.eq_ignore_ascii_case(expected.trim()) {
                return Err(format!(
                    "SHA-256 不匹配：期望 {}，实际 {}",
                    expected.trim(),
                    actual
                ));
            }
            println!("  校验通过");
        }
    }

    println!("下载完成: {output}（{bytes} 字节）");
    Ok(())
}

fn command_releases(args: &[String]) -> Result<(), String> {
    let (_, options) = parse(args);
    let beta = options.contains_key("beta")
        || options.contains_key("pre")
        || options.contains_key("prerelease");

    let releases = github::fetch(github::DEFAULT_REPO)?;
    println!("仓库: {}", github::DEFAULT_REPO);

    let selected = github::pick(&releases, options.get("version").map(|s| s.as_str()), beta);
    let selected_tag = selected
        .as_ref()
        .map(|r| r.tag_name.clone())
        .unwrap_or_default();

    for release in releases.iter().filter(|r| !r.draft) {
        let mark = if release.tag_name == selected_tag {
            "  ← 将安装"
        } else {
            ""
        };
        println!(
            "  {:<12} {:<7} {} {}",
            release.tag_name,
            release.channel(),
            release.published_at.as_deref().unwrap_or("-"),
            mark
        );
        for asset in &release.assets {
            println!(
                "      - {}（{} MB，sha256:{}）",
                asset.name,
                asset.size / (1024 * 1024),
                if asset.digest.is_some() { "有" } else { "无" }
            );
        }
    }

    match selected {
        Ok(release) => {
            println!(
                "\n当前通道: {}",
                if beta {
                    "beta 预览版"
                } else {
                    "最新稳定版"
                }
            );
            println!("目标版本: {}（{}）", release.tag_name, release.channel());
            let asset = github::pick_asset(release)?;
            println!("目标资产: {}", asset.name);
            let sha = github::asset_sha256(asset);
            if !sha.is_empty() {
                println!("SHA-256  : {sha}");
            }
        }
        Err(error) => println!("\n未解析到目标版本: {error}"),
    }
    Ok(())
}

fn command_manifest(args: &[String]) -> Result<(), String> {
    let (_, options) = parse(args);
    let source = manifest::resolve_source(options.get("manifest").map(|s| s.as_str()));
    println!("清单来源: {source}");

    let manifest = manifest::load(&source)?;
    println!("包含 {} 个包:", manifest.packages.len());
    for package in &manifest.packages {
        let kind = if package.kind.is_empty() {
            if package.url.to_ascii_lowercase().ends_with(".zip") {
                "zip"
            } else {
                "file"
            }
        } else {
            package.kind.as_str()
        };
        println!(
            "  {:<10} {:<10} {:<6} {}",
            package.name, package.version, kind, package.description
        );
        println!("  {:<10} {:<10} {:<6} {}", "", "", "", package.url);
    }
    Ok(())
}

fn print_help() {
    println!("WebsiteBlocker 包管理器 (pkgmgr) {VERSION}");
    println!("负责组件的下载、安装、卸载与更新\n");
    println!("用法: pkgmgr <命令> [参数]\n");
    println!("命令:");
    println!("  list                          列出已安装的包");
    println!("  install <包名> [选项]         下载并安装包");
    println!("  uninstall <包名>              卸载包");
    println!("  update <包名> [选项]          检查并更新包");
    println!("  download <url> --out <文件>   仅下载文件（可配合 --sha256 校验）");
    println!("  releases [--beta]             查看后端 Release（稳定版/预览版）");
    println!("  manifest                      查看当前清单内容\n");
    println!("选项:");
    println!("  --manifest <url|文件>         指定清单（默认取 WBM_PACKAGE_MANIFEST 或内置地址）");
    println!("  --url <下载地址>              覆盖清单中的下载地址");
    println!("  --version <版本>              指定版本（如 2.0 或 v2.0）");
    println!("  --beta                        使用 beta 预览版（install/update 后端时生效）");
    println!("  --kind <zip|file>             包类型（默认按扩展名推断）");
    println!("  --entry <文件>                包内程序相对路径（backend 默认 WebsiteBlockerBackend.exe）");
    println!("  --sha256 <哈希>               校验下载文件");
    println!("  --mirror <auto|cn|direct>     下载线路（默认 auto：中国区走加速镜像）");
    println!("  --force                       强制重装/更新");
    println!(
        "\n后端 Releases 来源: https://github.com/{}",
        github::DEFAULT_REPO
    );
    println!("中国镜像: https://eo.gh-proxy.cn/github/<原始链接>、https://gh.gh-proxy.cn/github/<原始链接>，失败自动回退源地址");
}
