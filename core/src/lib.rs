//! Núcleo de Moonlight Source: habla con Sunshine y entrega vídeo y audio codificados por una API C.
//! La interfaz está descrita en `src/moonlight_core.h`.

mod identity;
mod logger;
mod session;

use std::{
    ffi::{CStr, CString, c_char, c_void},
    fmt::Display,
    path::{Path, PathBuf},
    sync::Arc,
    time::Duration,
};

use moonlight_common::{
    crypto::{CryptoProvider, rustcrypto},
    types::{error::Error, video::frame::VideoFrameMetadata},
};
use tokio::{
    runtime::{Builder, Runtime},
    sync::{Notify, watch},
    task::JoinHandle,
};

use session::Target;

#[allow(deprecated)] // "ring" no ofrece TLS poscuántico; Sunshine tampoco lo exige.
pub static PROVIDER: CryptoProvider = rustcrypto::CRYPTO_PROVIDER;

/// Un fallo que se muestra al usuario: clave de traducción y detalle opcional.
#[derive(Debug)]
pub struct Failure {
    pub key: &'static str,
    pub detail: Option<String>,
    /// Si tiene sentido volver a intentarlo sin que el usuario cambie nada.
    pub retry: bool,
}

impl Failure {
    pub fn new(key: &'static str) -> Self {
        Self {
            key,
            detail: None,
            retry: false,
        }
    }
    pub fn detail(key: &'static str, detail: impl Display) -> Self {
        Self {
            detail: Some(detail.to_string()),
            ..Self::new(key)
        }
    }
    pub fn retry(mut self) -> Self {
        self.retry = true;
        self
    }
    fn text(&self) -> String {
        match &self.detail {
            Some(detail) => format!("{}\n{detail}", self.key),
            None => self.key.to_string(),
        }
    }
}

impl From<Error> for Failure {
    fn from(err: Error) -> Self {
        match err {
            Error::SettingHdrNotSupported => Self::new("Error.HdrNotSupported"),
            Error::NotPaired | Error::Unauthenticated => Self::new("Error.NotPaired"),
            Error::StatusCode { code: 401, .. } => Self::new("Error.NotPaired"),
            Error::PairingFailedWrongPin => Self::new("Error.WrongPin"),
            Error::PairingFailedAlreadyInProgress => Self::new("Error.PairingInProgress"),
            Error::PairingFailed => Self::new("Error.PairingFailed"),
            Error::ConnectionTimeout | Error::ConnectionFailed => {
                Self::new("Error.Unreachable").retry()
            }
            Error::Io(err) => Self::detail("Error.Unreachable", err).retry(),
            Error::StatusCode { code, reason } => {
                Self::detail("Error.Host", format!("{reason} ({code})")).retry()
            }
            other => Self::detail("Error.Connection", other).retry(),
        }
    }
}

#[repr(u32)]
#[derive(Clone, Copy)]
pub enum EventKind {
    Idle = 0,
    Connecting = 1,
    Connected = 2,
    Error = 3,
    PairOk = 4,
    PairFailed = 5,
    Apps = 6,
    AppsFailed = 7,
}

#[repr(C)]
pub struct VideoSetupC {
    pub codec: u32,
    pub ten_bit: bool,
    pub width: u32,
    pub height: u32,
    pub fps: u32,
}

#[repr(C)]
pub struct AudioSetupC {
    pub sample_rate: u32,
    pub channels: u32,
    pub streams: u32,
    pub coupled_streams: u32,
    pub mapping: [u8; 8],
}

#[repr(C)]
#[derive(Clone, Copy)]
pub struct Callbacks {
    user: *mut c_void,
    event: extern "C" fn(*mut c_void, u32, *const c_char),
    setup: extern "C" fn(*mut c_void, *const VideoSetupC, *const AudioSetupC),
    video: extern "C" fn(*mut c_void, *const u8, usize, bool, u64, u32, u32),
    audio: extern "C" fn(*mut c_void, *const u8, usize, u64),
}

// SAFETY: el contrato de la cabecera exige callbacks invocables desde cualquier hilo.
unsafe impl Send for Callbacks {}
unsafe impl Sync for Callbacks {}

impl Callbacks {
    pub fn event(&self, kind: EventKind, text: &str) {
        let text = CString::new(text.replace('\0', "")).unwrap_or_default();
        (self.event)(self.user, kind as u32, text.as_ptr());
    }
    pub fn failure(&self, kind: EventKind, failure: &Failure) {
        self.event(kind, &failure.text());
    }
    pub fn setup(&self, video: &VideoSetupC, audio: &AudioSetupC) {
        (self.setup)(self.user, video, audio);
    }
    pub fn video(&self, data: &[u8], keyframe: bool, meta: &VideoFrameMetadata) {
        let ts = meta.timestamp.as_nanos() as u64;
        let latency = meta.host_processing_latency.unwrap_or_default();
        (self.video)(
            self.user,
            data.as_ptr(),
            data.len(),
            keyframe,
            ts,
            meta.frame_index.0,
            latency.as_micros() as u32,
        );
    }
    pub fn audio(&self, data: &[u8], timestamp: Duration) {
        (self.audio)(self.user, data.as_ptr(), data.len(), timestamp.as_nanos() as u64);
    }
}

pub struct Shared {
    pub callbacks: Callbacks,
    pub dir: PathBuf,
    pub idr: Notify,
    pub target: watch::Sender<Target>,
}

#[repr(C)]
pub struct ConfigC {
    address: *const c_char,
    port: u16,
    app: *const c_char,
    width: u32,
    height: u32,
    fps: u32,
    bitrate_kbps: u32,
    codec: u32,
    slices: u32,
    hdr: bool,
    play_audio_on_host: bool,
    replace_running_app: bool,
    quit_app_on_stop: bool,
    reconnect: bool,
}

pub struct Session {
    runtime: Runtime,
    main: JoinHandle<()>,
    pairing: Option<JoinHandle<()>>,
    shared: Arc<Shared>,
}

/// # Safety
/// `ptr` debe ser NULL o una cadena C válida.
unsafe fn string(ptr: *const c_char) -> String {
    if ptr.is_null() {
        return String::new();
    }
    unsafe { CStr::from_ptr(ptr) }
        .to_string_lossy()
        .trim()
        .to_string()
}

#[unsafe(no_mangle)]
pub extern "C" fn ml_set_logger(log: logger::LogFn) {
    logger::init(log);
}

/// # Safety
/// Los punteros deben cumplir lo descrito en la cabecera.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn ml_session_create(
    identity_dir: *const c_char,
    callbacks: *const Callbacks,
) -> *mut Session {
    let runtime = match Builder::new_multi_thread()
        .worker_threads(2)
        .thread_name("moonlight-source")
        .enable_all()
        .build()
    {
        Ok(runtime) => runtime,
        Err(err) => {
            tracing::error!("no se pudo iniciar el núcleo: {err}");
            return std::ptr::null_mut();
        }
    };

    let shared = Arc::new(Shared {
        callbacks: unsafe { *callbacks },
        dir: PathBuf::from(unsafe { string(identity_dir) }),
        idr: Notify::new(),
        target: watch::channel(Target::default()).0,
    });
    let main = runtime.spawn(session::supervise(shared.clone()));

    Box::into_raw(Box::new(Session {
        runtime,
        main,
        pairing: None,
        shared,
    }))
}

/// # Safety
/// `session` debe venir de `ml_session_create` y no volver a usarse.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn ml_session_destroy(session: *mut Session) {
    if session.is_null() {
        return;
    }
    let session = *unsafe { Box::from_raw(session) };
    session.shared.target.send_modify(|t| t.quit = true);
    // Margen para despedirse del host; si no responde, se corta.
    session.runtime.block_on(async {
        let _ = tokio::time::timeout(Duration::from_secs(4), session.main).await;
    });
    session.runtime.shutdown_timeout(Duration::from_secs(2));
}

/// # Safety
/// `session` válido; `config` NULL o válido.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn ml_session_set_config(session: *mut Session, config: *const ConfigC) {
    let session = unsafe { &*session };
    let config = unsafe { config.as_ref() }.map(|c| session::Config {
        address: unsafe { string(c.address) },
        port: c.port,
        app: unsafe { string(c.app) },
        width: c.width,
        height: c.height,
        fps: c.fps,
        bitrate_kbps: c.bitrate_kbps,
        codec: c.codec,
        slices: c.slices,
        hdr: c.hdr,
        play_audio_on_host: c.play_audio_on_host,
        replace_running_app: c.replace_running_app,
        quit_app_on_stop: c.quit_app_on_stop,
        reconnect: c.reconnect,
    });
    session.shared.target.send_if_modified(|target| {
        let changed = target.config != config;
        target.config = config;
        changed
    });
}

/// # Safety
/// `session` válido.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn ml_session_reconnect(session: *mut Session) {
    let session = unsafe { &*session };
    session.shared.target.send_modify(|t| t.attempt += 1);
}

/// # Safety
/// `session` válido.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn ml_session_request_idr(session: *mut Session) {
    unsafe { &*session }.shared.idr.notify_one();
}

/// # Safety
/// `session` y `address` válidos; `pin_out` con espacio para 5 bytes.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn ml_session_pair(
    session: *mut Session,
    address: *const c_char,
    port: u16,
    pin_out: *mut c_char,
) -> bool {
    let session = unsafe { &mut *session };
    let Some(pin) = identity::random_pin() else {
        return false;
    };
    for (i, digit) in pin.iter().enumerate() {
        unsafe { *pin_out.add(i) = (b'0' + digit) as c_char };
    }
    unsafe { *pin_out.add(4) = 0 };

    // Un intento nuevo sustituye al anterior, cuyo PIN ya no se muestra.
    if let Some(previous) = session.pairing.take() {
        previous.abort();
    }
    let address = unsafe { string(address) };
    let shared = session.shared.clone();
    session.pairing = Some(
        session
            .runtime
            .spawn(async move { session::pair(&shared, address, port, pin).await }),
    );
    true
}

/// # Safety
/// `session` y `address` válidos.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn ml_session_list_apps(
    session: *mut Session,
    address: *const c_char,
    port: u16,
) {
    let session = unsafe { &*session };
    let address = unsafe { string(address) };
    let shared = session.shared.clone();
    session
        .runtime
        .spawn(async move { session::list_apps(&shared, &address, port).await });
}

/// # Safety
/// Cadenas C válidas.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn ml_is_paired(
    identity_dir: *const c_char,
    address: *const c_char,
    port: u16,
) -> bool {
    let dir = unsafe { string(identity_dir) };
    identity::is_paired(Path::new(&dir), &unsafe { string(address) }, port)
}
