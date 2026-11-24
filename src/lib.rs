//! C ABI async wrapper over the embeddable `ubit` SDK for `peartube-ubit-bare`.
//! Runs `ubit::Client` on a lightweight shared Tokio runtime with public-IP SSRF enforcement,
//! verified `rustls` TLS, per-call audio-mode isolation, live progress callbacks, and cancellation.

use std::ffi::{c_char, c_void, CStr, CString};
use std::path::{Path, PathBuf};
use std::ptr;
use std::sync::OnceLock;
use std::time::Duration;

use serde_json::Value;
use tokio::runtime::{Builder, Runtime};

pub struct UbitBareCancel {
    token: ubit::CancelToken,
}

type InfoCb = extern "C" fn(ctx: *mut c_void, status: i32, err: *const c_char, json: *const c_char);
type ProgressCb = extern "C" fn(ctx: *mut c_void, bytes: u64, total: i64);
type DownloadCb = extern "C" fn(
    ctx: *mut c_void,
    status: i32,
    err: *const c_char,
    path: *const c_char,
    size: i64,
);

struct SendPtr(*mut c_void);
unsafe impl Send for SendPtr {}

impl SendPtr {
    fn as_ptr(&self) -> *mut c_void {
        self.0
    }
}

fn runtime() -> &'static Runtime {
    static RT: OnceLock<Runtime> = OnceLock::new();
    RT.get_or_init(|| {
        Builder::new_multi_thread()
            .worker_threads(2)
            .thread_name("peartube-ubit")
            .enable_all()
            .build()
            .expect("peartube-ubit-bare tokio runtime")
    })
}

fn cstr_to_string(ptr: *const c_char) -> String {
    if ptr.is_null() {
        return String::new();
    }
    unsafe { CStr::from_ptr(ptr) }.to_string_lossy().into_owned()
}

fn to_cstring(text: &str) -> CString {
    match CString::new(text) {
        Ok(s) => s,
        Err(_) => {
            let cleaned: String = text.chars().filter(|&c| c != '\0').collect();
            CString::new(cleaned).unwrap_or_default()
        }
    }
}

fn clean_error_line(raw: &str, fallback: &str) -> String {
    let trimmed = raw.trim();
    if trimmed.is_empty() {
        return fallback.to_owned();
    }
    let line = trimmed
        .lines()
        .find(|l| l.trim_start().to_ascii_lowercase().starts_with("error:"))
        .or_else(|| trimmed.lines().next())
        .unwrap_or(fallback)
        .trim();
    let stripped = if line.len() >= 6 && line[..6].eq_ignore_ascii_case("error:") {
        line[6..].trim()
    } else {
        line
    };
    let out: String = stripped.chars().take(200).collect();
    if out.is_empty() {
        fallback.to_owned()
    } else {
        out
    }
}

fn tag_status(msg: &str) -> i32 {
    let lower = msg.to_ascii_lowercase();
    if lower
        .split(|c: char| !c.is_ascii_alphanumeric())
        .any(|w| w == "drm")
    {
        return 451;
    }
    for token in msg.split(|c: char| !c.is_ascii_digit()) {
        match token {
            "401" => return 401,
            "403" => return 403,
            "404" => return 404,
            "410" => return 410,
            "451" => return 451,
            _ => {}
        }
    }
    0
}

/// Mirror `peartube-native`'s `audio_config`: isolate `-a` mode in a temporary settings folder
/// while keeping the operator's `cookies.txt` path intact and leaving concurrent video jobs untouched.
fn audio_config(base: &Path) -> std::io::Result<tempfile::TempDir> {
    let mut builder = tempfile::Builder::new();
    #[cfg(unix)]
    {
        use std::os::unix::fs::PermissionsExt;
        builder.permissions(std::fs::Permissions::from_mode(0o700));
    }
    let dir = builder.prefix("peartube-ubit-").tempdir()?;
    let mut settings = match std::fs::read(base.join("settings.json")) {
        Ok(bytes) => {
            serde_json::from_slice::<serde_json::Map<String, Value>>(&bytes).unwrap_or_default()
        }
        Err(e) if e.kind() == std::io::ErrorKind::NotFound => serde_json::Map::new(),
        Err(e) => return Err(e),
    };
    if settings
        .get("cookies")
        .and_then(Value::as_str)
        .unwrap_or("builtin")
        == "builtin"
    {
        let jar = std::path::absolute(base.join("cookies.txt"))?;
        settings.insert(
            "cookies".to_owned(),
            Value::from(jar.to_string_lossy().as_ref()),
        );
    }
    settings.insert("mode".to_owned(), Value::from("audio"));
    let mut file = std::fs::OpenOptions::new();
    file.write(true).create_new(true);
    #[cfg(unix)]
    {
        use std::os::unix::fs::OpenOptionsExt;
        file.mode(0o600);
    }
    serde_json::to_writer(file.open(dir.path().join("settings.json"))?, &settings)?;
    Ok(dir)
}

#[unsafe(no_mangle)]
pub extern "C" fn ubit_bare_cancel_new() -> *mut UbitBareCancel {
    Box::into_raw(Box::new(UbitBareCancel {
        token: ubit::CancelToken::new(),
    }))
}

#[unsafe(no_mangle)]
pub extern "C" fn ubit_bare_cancel_trip(cancel: *mut UbitBareCancel) {
    if cancel.is_null() {
        return;
    }
    let handle = unsafe { &*cancel };
    handle.token.cancel();
}

#[unsafe(no_mangle)]
pub extern "C" fn ubit_bare_cancel_free(cancel: *mut UbitBareCancel) {
    if cancel.is_null() {
        return;
    }
    unsafe {
        drop(Box::from_raw(cancel));
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn ubit_bare_info_async(
    url: *const c_char,
    config_dir: *const c_char,
    timeout_ms: u64,
    cancel: *mut UbitBareCancel,
    cb: Option<InfoCb>,
    ctx: *mut c_void,
) {
    let Some(cb) = cb else { return };
    let url = cstr_to_string(url);
    let config_dir = cstr_to_string(config_dir);
    let cancel_token = if cancel.is_null() {
        None
    } else {
        Some(unsafe { &*cancel }.token.clone())
    };
    let ctx_ptr = SendPtr(ctx);
    let timeout = Duration::from_millis(if timeout_ms == 0 { 45_000 } else { timeout_ms });

    runtime().spawn(async move {
        let ctx_ptr = ctx_ptr;
        let cfg = if config_dir.is_empty() {
            None
        } else {
            Some(PathBuf::from(config_dir))
        };
        let res = ubit::Client::new()
            .info_json(
                &url,
                ubit::InfoOptions {
                    config_dir: cfg,
                    timeout,
                    cancel: cancel_token,
                },
            )
            .await;
        match res {
            Ok(val) => {
                if val.get("isDRM").and_then(Value::as_bool).unwrap_or(false) {
                    let msg = to_cstring("This video is DRM-protected");
                    cb(ctx_ptr.0, 451, msg.as_ptr(), ptr::null());
                } else {
                    match serde_json::to_string(&val) {
                        Ok(json) => {
                            let cjson = to_cstring(&json);
                            cb(ctx_ptr.0, 0, ptr::null(), cjson.as_ptr());
                        }
                        Err(err) => {
                            let msg = to_cstring(&err.to_string());
                            cb(ctx_ptr.0, 500, msg.as_ptr(), ptr::null());
                        }
                    }
                }
            }
            Err(err) if err.is_drm() => {
                let msg = to_cstring("This video is DRM-protected");
                cb(ctx_ptr.0, 451, msg.as_ptr(), ptr::null());
            }
            Err(err) if err.is_cancelled() => {
                let msg = to_cstring("Cancelled");
                cb(ctx_ptr.0, 0, msg.as_ptr(), ptr::null());
            }
            Err(err) if err.is_timed_out() => {
                let msg = to_cstring("Timed out reading page metadata");
                cb(ctx_ptr.0, 504, msg.as_ptr(), ptr::null());
            }
            Err(err) => {
                let text = clean_error_line(&err.message, "This page has no video ubit can read");
                let status = tag_status(&text);
                let msg = to_cstring(&text);
                cb(ctx_ptr.0, status, msg.as_ptr(), ptr::null());
            }
        }
    });
}

#[unsafe(no_mangle)]
pub extern "C" fn ubit_bare_download_async(
    url: *const c_char,
    out_dir: *const c_char,
    config_dir: *const c_char,
    stall_timeout_ms: u64,
    audio: i32,
    cancel: *mut UbitBareCancel,
    prog_cb: Option<ProgressCb>,
    done_cb: Option<DownloadCb>,
    ctx: *mut c_void,
) {
    let Some(done_cb) = done_cb else { return };
    let url = cstr_to_string(url);
    let out_dir = cstr_to_string(out_dir);
    let config_dir = cstr_to_string(config_dir);
    let cancel_token = if cancel.is_null() {
        None
    } else {
        Some(unsafe { &*cancel }.token.clone())
    };
    let ctx_ptr = SendPtr(ctx);
    let prog_ctx = SendPtr(ctx);
    let stall_timeout = Duration::from_millis(if stall_timeout_ms == 0 {
        30_000
    } else {
        stall_timeout_ms
    });

    runtime().spawn(async move {
        let ctx_ptr = ctx_ptr;
        if cancel_token.as_ref().is_some_and(ubit::CancelToken::is_cancelled) {
            let msg = to_cstring("Cancelled");
            done_cb(ctx_ptr.0, 0, msg.as_ptr(), ptr::null(), -1);
            return;
        }
        let base_cfg = if config_dir.is_empty() {
            std::env::temp_dir().join("peartube-ubit")
        } else {
            PathBuf::from(&config_dir)
        };
        let audio_dir = if audio != 0 {
            match audio_config(&base_cfg) {
                Ok(dir) => Some(dir),
                Err(err) => {
                    let msg = to_cstring(&err.to_string());
                    done_cb(ctx_ptr.0, 500, msg.as_ptr(), ptr::null(), -1);
                    return;
                }
            }
        } else {
            None
        };
        let cfg = audio_dir
            .as_ref()
            .map_or(base_cfg, |d| d.path().to_path_buf());

        let on_progress = prog_cb.map(|cb| {
            let pctx = prog_ctx;
            Box::new(move |p: ubit::Progress| {
                let total = p
                    .total
                    .and_then(|t| i64::try_from(t).ok())
                    .filter(|&t| t > 0)
                    .unwrap_or(-1);
                cb(pctx.as_ptr(), p.downloaded, total);
            }) as ubit::ProgressCallback
        });

        let res = ubit::Client::new()
            .download(
                &url,
                Path::new(&out_dir),
                ubit::DownloadOptions {
                    config_dir: Some(cfg),
                    connections: 8,
                    stall_timeout,
                    cancel: cancel_token.clone(),
                    on_progress,
                    on_stage: None,
                },
            )
            .await;

        drop(audio_dir);

        if cancel_token.as_ref().is_some_and(ubit::CancelToken::is_cancelled) {
            let msg = to_cstring("Cancelled");
            done_cb(ctx_ptr.0, 0, msg.as_ptr(), ptr::null(), -1);
            return;
        }

        match res {
            Ok(dl) => {
                let cpath = to_cstring(&dl.path.to_string_lossy());
                let size = i64::try_from(dl.size).unwrap_or(-1);
                done_cb(ctx_ptr.0, 0, ptr::null(), cpath.as_ptr(), size);
            }
            Err(err) if err.is_cancelled() => {
                let msg = to_cstring("Cancelled");
                done_cb(ctx_ptr.0, 0, msg.as_ptr(), ptr::null(), -1);
            }
            Err(err) if err.is_timed_out() => {
                let msg = to_cstring("Source stalled");
                done_cb(ctx_ptr.0, 504, msg.as_ptr(), ptr::null(), -1);
            }
            Err(err) if err.is_drm() => {
                let msg = to_cstring("This video is DRM-protected");
                done_cb(ctx_ptr.0, 451, msg.as_ptr(), ptr::null(), -1);
            }
            Err(err) => {
                let text = clean_error_line(&err.message, "ubit failed to download this page");
                let status = tag_status(&text);
                let msg = to_cstring(&text);
                done_cb(ctx_ptr.0, status, msg.as_ptr(), ptr::null(), -1);
            }
        }
    });
}
