use sha2::{Digest, Sha256};
use std::fs::{self, File};
use std::io::{self, Read};
use std::path::{Component, Path, PathBuf};

pub fn sha256_file(path: &Path) -> Result<String, String> {
    let mut file =
        File::open(path).map_err(|e| format!("打开文件失败（{}）: {e}", path.display()))?;
    let mut hasher = Sha256::new();
    let mut buffer = [0u8; 64 * 1024];
    loop {
        let read = file
            .read(&mut buffer)
            .map_err(|e| format!("读取文件失败: {e}"))?;
        if read == 0 {
            break;
        }
        hasher.update(&buffer[..read]);
    }
    Ok(format!("{:x}", hasher.finalize()))
}

pub fn extract_zip(zip_path: &Path, dest: &Path) -> Result<(), String> {
    let file = File::open(zip_path).map_err(|e| format!("打开压缩包失败: {e}"))?;
    let mut archive = zip::ZipArchive::new(file).map_err(|e| format!("解析 ZIP 失败: {e}"))?;

    for index in 0..archive.len() {
        let mut entry = archive
            .by_index(index)
            .map_err(|e| format!("读取 ZIP 条目失败: {e}"))?;

        // enclosed_name 会拒绝 ../ 与绝对路径，避免解压越界
        let Some(relative) = entry.enclosed_name() else {
            return Err(format!("ZIP 中包含非法路径: {}", entry.name()));
        };
        let output = dest.join(&relative);

        if entry.is_dir() {
            fs::create_dir_all(&output).map_err(|e| format!("创建目录失败: {e}"))?;
            continue;
        }

        if let Some(parent) = output.parent() {
            fs::create_dir_all(parent).map_err(|e| format!("创建目录失败: {e}"))?;
        }
        let mut out = File::create(&output)
            .map_err(|e| format!("创建文件失败（{}）: {e}", output.display()))?;
        io::copy(&mut entry, &mut out).map_err(|e| format!("写入文件失败: {e}"))?;
    }
    Ok(())
}

pub fn copy_single_file(
    source: &Path,
    dest_dir: &Path,
    entry_name: &str,
) -> Result<PathBuf, String> {
    let relative = if entry_name.trim().is_empty() {
        source
            .file_name()
            .map(PathBuf::from)
            .ok_or_else(|| "无法确定下载文件的名称".to_string())?
    } else {
        let candidate = Path::new(entry_name.trim());
        if candidate.is_absolute()
            || candidate
                .components()
                .any(|c| matches!(c, Component::ParentDir))
        {
            return Err("非法的 entry 路径".to_string());
        }
        candidate.to_path_buf()
    };

    let output = dest_dir.join(&relative);
    if let Some(parent) = output.parent() {
        fs::create_dir_all(parent).map_err(|e| format!("创建目录失败: {e}"))?;
    }
    fs::copy(source, &output).map_err(|e| format!("复制文件失败: {e}"))?;
    Ok(output)
}
