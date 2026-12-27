// API C del núcleo en Rust (core/src/lib.rs). Ambos archivos deben coincidir.
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct ml_session ml_session;

enum ml_event {
	ML_EVENT_IDLE = 0,       // text: vacío
	ML_EVENT_CONNECTING = 1, // text: vacío
	ML_EVENT_CONNECTED = 2,  // text: vacío
	ML_EVENT_ERROR = 3,      // text: "Clave.De.Traducción" o "Clave\ndetalle"
	ML_EVENT_PAIR_OK = 4,    // text: vacío
	ML_EVENT_PAIR_FAILED = 5, // text: como en ML_EVENT_ERROR
	ML_EVENT_APPS = 6,        // text: nombres separados por '\n'
	ML_EVENT_APPS_FAILED = 7, // text: como en ML_EVENT_ERROR
};

enum ml_codec { ML_CODEC_AUTO = 0, ML_CODEC_H264 = 1, ML_CODEC_H265 = 2, ML_CODEC_AV1 = 3 };

struct ml_config {
	const char *address;
	uint16_t port;
	const char *app; // vacío = primera de la lista
	uint32_t width;
	uint32_t height;
	uint32_t fps;
	uint32_t bitrate_kbps;
	uint32_t codec; // enum ml_codec
	uint32_t slices;
	bool hdr;
	bool play_audio_on_host;
	bool replace_running_app;
	bool quit_app_on_stop;
	bool reconnect;
};

struct ml_video_setup {
	uint32_t codec; // enum ml_codec, nunca ML_CODEC_AUTO
	bool ten_bit;
	uint32_t width;
	uint32_t height;
	uint32_t fps;
};

struct ml_audio_setup {
	uint32_t sample_rate;
	uint32_t channels;
	uint32_t streams;
	uint32_t coupled_streams;
	uint8_t mapping[8];
};

// Todas se llaman desde hilos del núcleo y no deben bloquear.
struct ml_callbacks {
	void *user;
	void (*event)(void *user, uint32_t event, const char *text);
	void (*setup)(void *user, const struct ml_video_setup *video, const struct ml_audio_setup *audio);
	void (*video)(void *user, const uint8_t *data, size_t size, bool keyframe, uint64_t timestamp_ns,
		      uint32_t frame_index, uint32_t host_latency_us); // latencia 0 = desconocida
	void (*audio)(void *user, const uint8_t *data, size_t size, uint64_t timestamp_ns);
};

// level: 1 = error, 2 = aviso, 3 = información
void ml_set_logger(void (*log)(uint32_t level, const char *text));

ml_session *ml_session_create(const char *identity_dir, const struct ml_callbacks *callbacks);
// Detiene todo y espera; después no se llama a ningún callback.
void ml_session_destroy(ml_session *session);

// config NULL = desconectar. Si no cambia nada respecto a la actual, no hace nada.
void ml_session_set_config(ml_session *session, const struct ml_config *config);
void ml_session_reconnect(ml_session *session);
void ml_session_request_idr(ml_session *session);

// Escribe el PIN (4 cifras y NUL) que hay que introducir en Sunshine.
bool ml_session_pair(ml_session *session, const char *address, uint16_t port, char pin_out[5]);
void ml_session_list_apps(ml_session *session, const char *address, uint16_t port);
bool ml_is_paired(const char *identity_dir, const char *address, uint16_t port);

#ifdef __cplusplus
}
#endif
