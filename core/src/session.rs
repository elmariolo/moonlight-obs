//! Ciclo de vida del stream: conectar, entregar datos, reconectar y aplicar cambios de ajustes.

use std::{pin::pin, sync::Arc, time::Duration};

use moonlight_common::{
    proto::stream::{
        audio::stream::AudioStreamEvent, control::stream::ControlStreamEvent,
        video::stream::VideoStreamEvent,
    },
    tokio::{MoonlightClient, MoonlightStream, MoonlightStreamEvent},
    types::{
        app::App,
        audio::AudioConfig,
        connection::{EncryptionFlags, MoonlightStreamSettings, StreamingConfig},
        control::{
            ActiveGamepads,
            packet::{ControlPacket, TerminationReason},
        },
        http::pair::PairPin,
        video::{
            ColorRange, ColorSpace, FrameType, ServerCodecModeSupport, VideoCapabilities,
            VideoFormat, VideoFormats,
        },
    },
};
use tokio::{
    select,
    sync::watch,
    time::{Instant, sleep, timeout},
};
use tracing::{info, warn};

use crate::{AudioSetupC, EventKind, Failure, PROVIDER, Shared, VideoSetupC, identity};

/// Tiempo sin cambios antes de aplicar ajustes nuevos (el usuario puede estar escribiendo).
const SETTLE: Duration = Duration::from_millis(900);
const FIRST_FRAME_TIMEOUT: Duration = Duration::from_secs(10);
const PACKET_SIZE: u32 = 1024;

const CODEC_H264: u32 = 1;
const CODEC_H265: u32 = 2;
const CODEC_AV1: u32 = 3;

#[derive(Debug, Clone, PartialEq)]
pub struct Config {
    pub address: String,
    pub port: u16,
    pub app: String,
    pub width: u32,
    pub height: u32,
    pub fps: u32,
    pub bitrate_kbps: u32,
    pub codec: u32,
    pub slices: u32,
    pub hdr: bool,
    pub play_audio_on_host: bool,
    pub replace_running_app: bool,
    pub quit_app_on_stop: bool,
    pub reconnect: bool,
}

#[derive(Debug, Clone, Default)]
pub struct Target {
    pub config: Option<Config>,
    pub attempt: u64,
    pub quit: bool,
}

enum End {
    /// El usuario cambió algo o se está cerrando.
    TargetChanged,
    /// El host dio la sesión por terminada.
    ClosedByHost,
}

/// Mantiene viva la tarea principal aunque la biblioteca entre en pánico.
pub async fn supervise(shared: Arc<Shared>) {
    loop {
        let task = tokio::spawn(run(shared.clone()));
        match task.await {
            Err(err) if err.is_panic() => {
                warn!("fallo interno en la sesión: {err}");
                let failure = Failure::new("Error.Internal");
                shared.callbacks.failure(EventKind::Error, &failure);
                sleep(Duration::from_secs(3)).await;
            }
            _ => return,
        }
    }
}

async fn run(shared: Arc<Shared>) {
    let mut target = shared.target.subscribe();
    let mut failures = 0u32;

    loop {
        let Target { config, quit, .. } = target.borrow_and_update().clone();
        if quit {
            return;
        }
        let Some(config) = config.filter(|c| !c.address.is_empty()) else {
            shared.callbacks.event(EventKind::Idle, "");
            failures = 0;
            if target.changed().await.is_err() {
                return;
            }
            continue;
        };

        if changed_within(&mut target, SETTLE).await {
            failures = 0;
            continue;
        }

        if failures == 0 {
            shared.callbacks.event(EventKind::Connecting, "");
        }

        let failure = match attempt(&shared, &config, &mut target, &mut failures).await {
            Ok(End::TargetChanged) => {
                failures = 0;
                continue;
            }
            Ok(End::ClosedByHost) => Failure::new("Error.ClosedByHost"),
            Err(failure) => failure,
        };

        warn!("stream detenido: {failure:?}");
        shared.callbacks.failure(EventKind::Error, &failure);

        if failure.retry && config.reconnect {
            failures += 1;
            let wait = Duration::from_secs((1 << failures.min(4)).min(10));
            if changed_within(&mut target, wait).await {
                failures = 0;
            }
        } else {
            if target.changed().await.is_err() {
                return;
            }
            failures = 0;
        }
    }
}

async fn changed_within(target: &mut watch::Receiver<Target>, wait: Duration) -> bool {
    timeout(wait, target.changed()).await.is_ok()
}

async fn attempt(
    shared: &Shared,
    config: &Config,
    target: &mut watch::Receiver<Target>,
    failures: &mut u32,
) -> Result<End, Failure> {
    let (mut client, mut stream) = select! {
        result = connect(shared, config) => result?,
        _ = target.changed() => return Ok(End::TargetChanged),
    };

    let result = pump(shared, &mut stream, target, failures).await;

    if matches!(result, Ok(End::TargetChanged)) {
        // Avisar al host para que libere la sesión enseguida.
        if stream.disconnect().is_ok() {
            let _ = timeout(Duration::from_secs(1), async {
                while stream.is_alive() {
                    if stream.drive().await.is_err() {
                        break;
                    }
                }
            })
            .await;
        }

        // Solo al detener: si únicamente cambian los ajustes, la app debe seguir abierta.
        let stopping = {
            let next = target.borrow();
            next.quit
                || next.config.as_ref().is_none_or(|n| {
                    n.address != config.address || n.port != config.port || n.app != config.app
                })
        };
        if stopping && config.quit_app_on_stop {
            match timeout(Duration::from_secs(2), client.cancel()).await {
                Ok(Ok(_)) => {}
                Ok(Err(err)) => warn!("no se pudo cerrar la app en el host: {err}"),
                Err(_) => warn!("el host no respondió al cerrar la app"),
            }
        }
    }
    result
}

fn paired_client(shared: &Shared, address: &str, port: u16) -> Result<MoonlightClient, Failure> {
    let server =
        identity::host(&shared.dir, address, port)?.ok_or(Failure::new("Error.NotPaired"))?;
    let (cert, key) = identity::client(&shared.dir)?;
    let mut client = MoonlightClient::new(address.to_string(), port, None, &PROVIDER)?;
    client.set_identity(cert, key, server)?;
    Ok(client)
}

fn report_apps(shared: &Shared, apps: &[App]) {
    let names: Vec<_> = apps.iter().map(|a| a.title.replace('\n', " ")).collect();
    shared.callbacks.event(EventKind::Apps, &names.join("\n"));
}

/// Formatos que se ofrecen al host según los ajustes.
fn video_formats(codec: u32, hdr: bool) -> Result<VideoFormats, Failure> {
    let h265 = if hdr {
        VideoFormats::H265 | VideoFormats::H265_MAIN10
    } else {
        VideoFormats::H265
    };
    let av1 = if hdr {
        VideoFormats::AV1_MAIN8 | VideoFormats::AV1_MAIN10
    } else {
        VideoFormats::AV1_MAIN8
    };
    match codec {
        CODEC_H264 if hdr => Err(Failure::new("Error.HdrNeedsCodec")),
        CODEC_H264 => Ok(VideoFormats::H264),
        CODEC_H265 => Ok(h265),
        CODEC_AV1 => Ok(av1),
        // La biblioteca prefiere AV1 siempre que se ofrezca, pero no todos los equipos lo
        // decodifican por hardware: en automático se usa H.265 y, si no lo hay, H.264.
        _ => Ok(VideoFormats::H264 | h265),
    }
}

async fn connect(
    shared: &Shared,
    config: &Config,
) -> Result<(MoonlightClient, MoonlightStream), Failure> {
    let formats = video_formats(config.codec, config.hdr)?;
    let mut client = paired_client(shared, &config.address, config.port)?;

    let info = client.server_info().await?;
    if !info.paired {
        return Err(Failure::new("Error.NotPaired"));
    }

    let modes = info.server_codec_mode_support;
    if config.hdr {
        let ten_bit = match config.codec {
            CODEC_AV1 => ServerCodecModeSupport::AV1_MAIN10,
            _ => ServerCodecModeSupport::HEVC_MAIN10,
        };
        if !modes.contains(ten_bit) {
            return Err(Failure::new("Error.HdrNotSupported"));
        }
    }

    let apps = client.app_list().await?;
    report_apps(shared, &apps);
    let app = if config.app.is_empty() {
        apps.first()
    } else {
        apps.iter().find(|a| a.title == config.app)
    }
    .ok_or_else(|| Failure::detail("Error.AppNotFound", &config.app))?;

    // Con una app en marcha el host solo permite reanudarla, sea cual sea la pedida.
    if info.current_game != 0 && info.current_game != app.id.0 {
        if !config.replace_running_app {
            let running = apps.iter().find(|a| a.id.0 == info.current_game);
            let name = running.map_or("?", |a| a.title.as_str());
            return Err(Failure::detail("Error.OtherAppRunning", name));
        }
        info!("cerrando la app en curso del host");
        client.cancel().await?;
    }

    let mut settings = MoonlightStreamSettings {
        width: config.width,
        height: config.height,
        fps: config.fps,
        fps_x100: config.fps * 100,
        bitrate: config.bitrate_kbps,
        packet_size: PACKET_SIZE,
        encryption_flags: EncryptionFlags::AUDIO,
        streaming_remotely: StreamingConfig::Auto,
        sops: true,
        hdr: config.hdr,
        supported_video_formats: formats,
        color_space: if config.hdr {
            ColorSpace::Rec2020
        } else {
            ColorSpace::Rec709
        },
        color_range: ColorRange::Limited,
        local_audio_play_mode: config.play_audio_on_host,
        audio_config: AudioConfig::STEREO,
        gamepads_attached: ActiveGamepads::empty(),
        gamepads_persist_after_disconnect: false,
        enable_mic: false,
    };
    settings.adjust_for_server(info.app_version, &info.gfe_version, modes)?;

    info!(
        "iniciando {}x{} a {} fps, {} kbps, hdr={}",
        config.width, config.height, config.fps, config.bitrate_kbps, config.hdr
    );
    let capabilities = VideoCapabilities {
        slices_per_frame: Some(config.slices.max(1)),
        ..Default::default()
    };
    let app_id = app.id;
    let stream = timeout(
        Duration::from_secs(30),
        client.start_stream(settings, capabilities, app_id),
    )
    .await
    .map_err(|_| Failure::new("Error.Unreachable").retry())??;

    let video = stream.video_setup();
    let audio = stream.audio_setup();
    let (codec, ten_bit) = match video.format {
        VideoFormat::H264 | VideoFormat::H264High8_444 => (CODEC_H264, false),
        VideoFormat::H265 | VideoFormat::H265Rext8_444 => (CODEC_H265, false),
        VideoFormat::H265Main10 | VideoFormat::H265Rext10_444 => (CODEC_H265, true),
        VideoFormat::Av1Main8 | VideoFormat::Av1High8_444 => (CODEC_AV1, false),
        VideoFormat::Av1Main10 | VideoFormat::Av1High10_444 => (CODEC_AV1, true),
    };
    info!("conectado, vídeo {:?}", video.format);

    shared.callbacks.setup(
        &VideoSetupC {
            codec,
            ten_bit,
            width: video.width,
            height: video.height,
            fps: config.fps,
        },
        &AudioSetupC {
            sample_rate: audio.sample_rate,
            channels: audio.channel_count,
            streams: audio.streams,
            coupled_streams: audio.coupled_streams,
            mapping: audio.mapping,
        },
    );
    Ok((client, stream))
}

async fn pump(
    shared: &Shared,
    stream: &mut MoonlightStream,
    target: &mut watch::Receiver<Target>,
    failures: &mut u32,
) -> Result<End, Failure> {
    let mut buffer = Vec::new();
    let mut got_video = false;
    let mut first_frame = pin!(sleep(FIRST_FRAME_TIMEOUT));
    let mut last_idr: Option<Instant> = None;
    let mut losses = 0u32;

    loop {
        if !stream.is_alive() {
            return Err(Failure::new("Error.ConnectionLost").retry());
        }

        let mut want_idr = false;
        select! {
            _ = target.changed() => return Ok(End::TargetChanged),
            _ = shared.idr.notified() => want_idr = true,
            _ = &mut first_frame, if !got_video => {
                return Err(Failure::new("Error.NoVideo").retry());
            }
            event = stream.drive() => match event? {
                MoonlightStreamEvent::Video(VideoStreamEvent::OnFrame(frame)) => {
                    if !got_video {
                        got_video = true;
                        *failures = 0;
                        shared.callbacks.event(EventKind::Connected, "");
                    }
                    buffer.clear();
                    for part in &frame.buffers {
                        buffer.extend_from_slice(&part.data);
                    }
                    let key = frame.parsed_frame_type == FrameType::Idr;
                    shared.callbacks.video(&buffer, key, &frame.metadata);
                }
                MoonlightStreamEvent::Video(VideoStreamEvent::SignalIdr) => {
                    want_idr = true;
                    losses += 1;
                    if losses.is_power_of_two() {
                        warn!("vídeo que no llegó a tiempo ({losses} veces): red lenta o host sobrecargado");
                    }
                }
                MoonlightStreamEvent::Audio(AudioStreamEvent::OnFrame(frame)) => {
                    shared.callbacks.audio(&frame.buffer, frame.timestamp);
                }
                MoonlightStreamEvent::Control(ControlStreamEvent::Packet(
                    ControlPacket::ServerTermination { reason },
                )) => {
                    return if reason == TerminationReason::GRACEFUL {
                        Ok(End::ClosedByHost)
                    } else {
                        Err(Failure::detail("Error.Terminated", format!("{reason:x?}")).retry())
                    };
                }
                MoonlightStreamEvent::Control(ControlStreamEvent::Disconnect) => {
                    return Err(Failure::new("Error.ConnectionLost").retry());
                }
                _ => {}
            }
        }

        if want_idr && last_idr.is_none_or(|t| t.elapsed() >= Duration::from_millis(250)) {
            last_idr = Some(Instant::now());
            if let Err(err) = stream.send_raw(ControlPacket::RequestIdr) {
                warn!("no se pudo pedir un fotograma clave: {err}");
            }
        }
    }
}

pub async fn pair(shared: &Shared, address: String, port: u16, pin: [u8; 4]) {
    let result: Result<(), Failure> = async {
        let pin = PairPin::from_array(pin).ok_or(Failure::new("Error.Internal"))?;
        let (cert, key) = identity::client(&shared.dir)?;
        let mut client = MoonlightClient::new(address.clone(), port, None, &PROVIDER)?;
        client.pair(cert, key, "roth".to_string(), pin).await?;
        let (_, _, server) = client.identity().ok_or(Failure::new("Error.PairingFailed"))?;
        identity::save_host(&shared.dir, &address, port, server)
    }
    .await;

    match result {
        Ok(()) => {
            shared.callbacks.event(EventKind::PairOk, "");
            list_apps(shared, &address, port).await;
            shared.target.send_modify(|t| t.attempt += 1);
        }
        Err(failure) => {
            warn!("vinculación fallida: {failure:?}");
            shared.callbacks.failure(EventKind::PairFailed, &failure);
        }
    }
}

pub async fn list_apps(shared: &Shared, address: &str, port: u16) {
    let result = async { Ok::<_, Failure>(paired_client(shared, address, port)?.app_list().await?) };
    match result.await {
        Ok(apps) => report_apps(shared, &apps),
        Err(failure) => shared.callbacks.failure(EventKind::AppsFailed, &failure),
    }
}
