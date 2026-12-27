//! Reenvía los mensajes de `tracing` al registro de OBS.

use std::{
    ffi::{CString, c_char},
    fmt::{self, Write},
    sync::OnceLock,
};

use tracing::{
    Event, Level, Metadata, Subscriber,
    field::{Field, Visit},
};
use tracing_subscriber::{Layer, layer::Context, layer::SubscriberExt};

pub type LogFn = extern "C" fn(level: u32, text: *const c_char);

static LOG: OnceLock<LogFn> = OnceLock::new();

struct Text(String);

impl Visit for Text {
    fn record_debug(&mut self, field: &Field, value: &dyn fmt::Debug) {
        let _ = if field.name() == "message" {
            write!(self.0, "{value:?}")
        } else {
            write!(self.0, " {}={value:?}", field.name())
        };
    }
}

struct ObsLayer;

fn wanted(meta: &Metadata<'_>) -> bool {
    if meta.target().starts_with("moonlight_source_core") {
        *meta.level() <= Level::INFO
    } else {
        *meta.level() <= Level::WARN
    }
}

impl<S: Subscriber> Layer<S> for ObsLayer {
    fn enabled(&self, meta: &Metadata<'_>, _: Context<'_, S>) -> bool {
        wanted(meta)
    }

    fn on_event(&self, event: &Event<'_>, _: Context<'_, S>) {
        let Some(log) = LOG.get() else { return };
        let mut text = Text(String::new());
        event.record(&mut text);

        let level = match *event.metadata().level() {
            Level::ERROR => 1,
            Level::WARN => 2,
            _ => 3,
        };
        if let Ok(text) = CString::new(text.0.replace('\0', "")) {
            log(level, text.as_ptr());
        }
    }
}

pub fn init(log: LogFn) {
    if LOG.set(log).is_ok() {
        let _ = tracing::subscriber::set_global_default(
            tracing_subscriber::registry().with(ObsLayer),
        );
    }
}
