use std::ffi::c_void;
use std::io::Write;
use std::path::Path;
use std::ptr::{null, null_mut};
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::Arc;
use std::time::Duration;

type Handle = *mut c_void;

const WINHTTP_ACCESS_TYPE_DEFAULT_PROXY: u32 = 0;
const WINHTTP_FLAG_SECURE: u32 = 0x0080_0000;
const WINHTTP_QUERY_FLAG_NUMBER: u32 = 0x2000_0000;
const WINHTTP_QUERY_STATUS_CODE: u32 = 19;
const WINHTTP_OPTION_REDIRECT_POLICY: u32 = 88;
const WINHTTP_OPTION_REDIRECT_POLICY_ALWAYS: u32 = 1;
const INTERNET_SCHEME_HTTPS: u32 = 2;

const USER_AGENT: &str = "WebsiteBlockerPkg/0.0.1";

#[repr(C)]
struct UrlComponents {
    dw_struct_size: u32,
    lpsz_scheme: *mut u16,
    dw_scheme_length: u32,
    n_scheme: u32,
    lpsz_host_name: *mut u16,
    dw_host_name_length: u32,
    n_port: u16,
    lpsz_user_name: *mut u16,
    dw_user_name_length: u32,
    lpsz_password: *mut u16,
    dw_password_length: u32,
    lpsz_url_path: *mut u16,
    dw_url_path_length: u32,
    lpsz_extra_info: *mut u16,
    dw_extra_info_length: u32,
}

#[link(name = "winhttp")]
extern "system" {
    fn WinHttpOpen(
        psz_agent: *const u16,
        dw_access_type: u32,
        psz_proxy: *const u16,
        psz_proxy_bypass: *const u16,
        dw_flags: u32,
    ) -> Handle;
    fn WinHttpConnect(
        h_session: Handle,
        pswz_server_name: *const u16,
        n_server_port: u16,
        dw_reserved: u32,
    ) -> Handle;
    fn WinHttpOpenRequest(
        h_connect: Handle,
        pwsz_verb: *const u16,
        pwsz_object_name: *const u16,
        pwsz_version: *const u16,
        pwsz_referrer: *const u16,
        ppwsz_accept_types: *const *const u16,
        dw_flags: u32,
    ) -> Handle;
    fn WinHttpSetTimeouts(
        h_internet: Handle,
        n_resolve_timeout: i32,
        n_connect_timeout: i32,
        n_send_timeout: i32,
        n_receive_timeout: i32,
    ) -> i32;
    fn WinHttpSetOption(
        h_internet: Handle,
        dw_option: u32,
        lp_buffer: *mut c_void,
        dw_buffer_length: u32,
    ) -> i32;
    fn WinHttpSendRequest(
        h_request: Handle,
        lpsz_headers: *const u16,
        dw_headers_length: u32,
        lp_optional: *mut c_void,
        dw_optional_length: u32,
        dw_total_length: u32,
        dw_context: usize,
    ) -> i32;
    fn WinHttpReceiveResponse(h_request: Handle, lp_reserved: *mut c_void) -> i32;
    fn WinHttpQueryHeaders(
        h_request: Handle,
        dw_info_level: u32,
        pwsz_name: *const u16,
        lp_buffer: *mut c_void,
        lpdw_buffer_length: *mut u32,
        lpdw_index: *mut u32,
    ) -> i32;
    fn WinHttpQueryDataAvailable(h_request: Handle, lpdw_available: *mut u32) -> i32;
    fn WinHttpReadData(
        h_request: Handle,
        lp_buffer: *mut c_void,
        dw_to_read: u32,
        lpdw_read: *mut u32,
    ) -> i32;
    fn WinHttpCloseHandle(h_internet: Handle) -> i32;
    fn WinHttpCrackUrl(
        pwsz_url: *const u16,
        dw_url_length: u32,
        dw_flags: u32,
        lp_url_components: *mut UrlComponents,
    ) -> i32;
    fn GetLastError() -> u32;
}

struct HandleGuard(Handle);

impl Drop for HandleGuard {
    fn drop(&mut self) {
        if !self.0.is_null() {
            unsafe {
                WinHttpCloseHandle(self.0);
            }
        }
    }
}

fn wide(text: &str) -> Vec<u16> {
    text.encode_utf16().chain(std::iter::once(0)).collect()
}

fn last_error(stage: &str) -> String {
    let code = unsafe { GetLastError() };
    format!("{stage} 失败，错误码 {code}")
}

struct ParsedUrl {
    host: Vec<u16>,
    path: Vec<u16>,
    port: u16,
    secure: bool,
}

fn parse_url(url: &str) -> Result<ParsedUrl, String> {
    let mut host_buf = [0u16; 512];
    let mut path_buf = [0u16; 4096];
    let mut extra_buf = [0u16; 2048];

    let mut components: UrlComponents = unsafe { std::mem::zeroed() };
    components.dw_struct_size = std::mem::size_of::<UrlComponents>() as u32;
    components.lpsz_host_name = host_buf.as_mut_ptr();
    components.dw_host_name_length = host_buf.len() as u32;
    components.lpsz_url_path = path_buf.as_mut_ptr();
    components.dw_url_path_length = path_buf.len() as u32;
    components.lpsz_extra_info = extra_buf.as_mut_ptr();
    components.dw_extra_info_length = extra_buf.len() as u32;

    let url_wide = wide(url);
    if unsafe { WinHttpCrackUrl(url_wide.as_ptr(), 0, 0, &mut components) } == 0 {
        return Err(last_error("解析 URL"));
    }

    let host = buf_to_string(&host_buf);
    if host.is_empty() {
        return Err("URL 缺少主机名".to_string());
    }

    let mut path = buf_to_string(&path_buf);
    if path.is_empty() {
        path.push('/');
    }
    path.push_str(&buf_to_string(&extra_buf));

    let secure = components.n_scheme == INTERNET_SCHEME_HTTPS;
    let port = if components.n_port != 0 {
        components.n_port
    } else if secure {
        443
    } else {
        80
    };

    Ok(ParsedUrl {
        host: wide(&host),
        path: wide(&path),
        port,
        secure,
    })
}

fn buf_to_string(buf: &[u16]) -> String {
    let len = buf.iter().position(|&c| c == 0).unwrap_or(buf.len());
    String::from_utf16_lossy(&buf[..len])
}

fn query_u32(handle: Handle, level: u32) -> Option<u32> {
    let mut value: u32 = 0;
    let mut size = std::mem::size_of::<u32>() as u32;
    let ok = unsafe {
        WinHttpQueryHeaders(
            handle,
            level | WINHTTP_QUERY_FLAG_NUMBER,
            null(),
            &mut value as *mut u32 as *mut c_void,
            &mut size,
            null_mut(),
        )
    };
    if ok != 0 {
        Some(value)
    } else {
        None
    }
}

/// 轻量 GET（WinHTTP 原生栈），用于 API/清单等小响应
fn request(
    url: &str,
    extra_headers: &str,
    max_bytes: usize,
    timeout_ms: u32,
) -> Result<Vec<u8>, String> {
    let parsed = parse_url(url)?;

    let session = HandleGuard(unsafe {
        WinHttpOpen(
            wide(USER_AGENT).as_ptr(),
            WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
            null(),
            null(),
            0,
        )
    });
    if session.0.is_null() {
        return Err(last_error("初始化 WinHTTP"));
    }

    let connect_timeout = timeout_ms.min(15_000) as i32;
    let io_timeout = timeout_ms as i32;
    unsafe {
        WinHttpSetTimeouts(session.0, 5_000, connect_timeout, io_timeout, io_timeout);
    }

    let connection =
        HandleGuard(unsafe { WinHttpConnect(session.0, parsed.host.as_ptr(), parsed.port, 0) });
    if connection.0.is_null() {
        return Err(last_error("连接服务器"));
    }

    let flags = if parsed.secure {
        WINHTTP_FLAG_SECURE
    } else {
        0
    };
    let request_handle = HandleGuard(unsafe {
        WinHttpOpenRequest(
            connection.0,
            wide("GET").as_ptr(),
            parsed.path.as_ptr(),
            null(),
            null(),
            null(),
            flags,
        )
    });
    if request_handle.0.is_null() {
        return Err(last_error("创建请求"));
    }

    let mut redirect_policy: u32 = WINHTTP_OPTION_REDIRECT_POLICY_ALWAYS;
    unsafe {
        WinHttpSetOption(
            request_handle.0,
            WINHTTP_OPTION_REDIRECT_POLICY,
            &mut redirect_policy as *mut u32 as *mut c_void,
            std::mem::size_of::<u32>() as u32,
        );
    }

    let headers = wide(extra_headers);
    if unsafe {
        WinHttpSendRequest(
            request_handle.0,
            headers.as_ptr(),
            headers.len().saturating_sub(1) as u32,
            null_mut(),
            0,
            0,
            0,
        )
    } == 0
    {
        return Err(last_error("发送请求"));
    }

    if unsafe { WinHttpReceiveResponse(request_handle.0, null_mut()) } == 0 {
        return Err(last_error("接收响应"));
    }

    let status = query_u32(request_handle.0, WINHTTP_QUERY_STATUS_CODE).unwrap_or(0);
    let success = (200..300).contains(&status);

    let mut buffer = vec![0u8; 64 * 1024];
    let mut body: Vec<u8> = Vec::new();
    let mut error_body: Vec<u8> = Vec::new();

    loop {
        let mut available: u32 = 0;
        if unsafe { WinHttpQueryDataAvailable(request_handle.0, &mut available) } == 0 {
            return Err(last_error("读取响应"));
        }
        if available == 0 {
            break;
        }

        let mut read: u32 = 0;
        let ok = unsafe {
            WinHttpReadData(
                request_handle.0,
                buffer.as_mut_ptr() as *mut c_void,
                buffer.len() as u32,
                &mut read,
            )
        };
        if ok == 0 {
            return Err(last_error("读取数据"));
        }
        if read == 0 {
            break;
        }

        let chunk = &buffer[..read as usize];
        if !success {
            if error_body.len() < 8192 {
                let remain = 8192 - error_body.len();
                error_body.extend_from_slice(&chunk[..chunk.len().min(remain)]);
            }
            continue;
        }

        if body.len() + chunk.len() > max_bytes {
            return Err("响应内容超过大小限制".to_string());
        }
        body.extend_from_slice(chunk);
    }

    if !success {
        let detail = String::from_utf8_lossy(&error_body);
        let detail = detail.trim();
        if detail.is_empty() {
            return Err(format!("HTTP 请求失败，状态码 {status}（{url}）"));
        }
        return Err(format!("HTTP 请求失败，状态码 {status}（{url}）：{detail}"));
    }

    Ok(body)
}

/// 普通小文件请求（清单、后端本地接口）
pub fn get_small(url: &str, max_bytes: usize, timeout_ms: u32) -> Result<Vec<u8>, String> {
    let headers = format!("User-Agent: {USER_AGENT}\r\n");
    request(url, &headers, max_bytes, timeout_ms)
}

/// GitHub API 请求（带 Accept 与可选 GITHUB_TOKEN）
pub fn get_github_json(url: &str, max_bytes: usize, timeout_ms: u32) -> Result<Vec<u8>, String> {
    let mut headers = format!(
        "User-Agent: {USER_AGENT}\r\nAccept: application/vnd.github+json\r\n\
         X-GitHub-Api-Version: 2022-11-28\r\n"
    );
    if let Ok(token) = std::env::var("GITHUB_TOKEN") {
        if !token.trim().is_empty() {
            headers.push_str(&format!("Authorization: Bearer {}\r\n", token.trim()));
        }
    }
    request(url, &headers, max_bytes, timeout_ms)
}

/// 使用 down（compio 运行时）从多个镜像并发下载，失败自动切换源
pub fn download_file(
    urls: &[String],
    output: &Path,
    expected_size: Option<u64>,
    show_progress: bool,
) -> Result<u64, String> {
    if urls.is_empty() {
        return Err("没有可用的下载地址".to_string());
    }
    if let Some(parent) = output.parent() {
        if !parent.as_os_str().is_empty() {
            std::fs::create_dir_all(parent).map_err(|e| format!("创建下载目录失败: {e}"))?;
        }
    }

    // 每次都从零开始，避免复用旧 .part 造成版本串包
    let part = down::part_path(output);
    let _ = std::fs::remove_file(&part);
    let _ = std::fs::remove_file(output);

    let runtime =
        compio::runtime::Runtime::new().map_err(|e| format!("初始化 compio 运行时失败: {e}"))?;

    let stop = Arc::new(AtomicBool::new(false));
    let progress = if show_progress {
        let stop = stop.clone();
        Some(std::thread::spawn(move || {
            let started = std::time::Instant::now();
            let mut last_second = u64::MAX;
            while !stop.load(Ordering::Relaxed) {
                let second = started.elapsed().as_secs();
                if second != last_second {
                    last_second = second;
                    eprint!("\r  下载中 {second}s   ");
                    let _ = std::io::stderr().flush();
                }
                std::thread::sleep(Duration::from_millis(200));
            }
        }))
    } else {
        None
    };

    let started = std::time::Instant::now();
    let download = runtime.block_on(async {
        let mut task = down::Get::new(urls.to_vec(), output)
            .conc(6)
            .timeout(Duration::from_secs(60));
        if let Some(size) = expected_size {
            if size > 0 {
                task = task.size(size);
            }
        }
        task.run().await
    });
    let elapsed = started.elapsed();

    stop.store(true, Ordering::Relaxed);
    if let Some(handle) = progress {
        let _ = handle.join();
        eprintln!();
    }

    let bytes = download.map_err(|e| format!("下载失败（已尝试 {} 条线路）: {e}", urls.len()))?;
    if show_progress {
        let seconds = elapsed.as_secs_f64().max(0.001);
        println!(
            "  完成: {:.1} MB，用时 {:.0}s，平均 {:.1} MB/s",
            bytes as f64 / 1024.0 / 1024.0,
            seconds,
            bytes as f64 / 1024.0 / 1024.0 / seconds
        );
    }
    Ok(bytes)
}
