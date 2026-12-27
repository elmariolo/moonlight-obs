#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <obs-module.h>
#include <util/platform.h>

#include "decoder.hpp"
#include "moonlight_core.h"

// Su cabecera (util/threading.h) usa intrínsecos exclusivos de MSVC.
extern "C" __declspec(dllimport) void os_set_thread_name(const char *name);

#define S_ADDRESS "address"
#define S_PORT "port"
#define S_APP "app"
#define S_RESOLUTION "resolution"
#define S_WIDTH "width"
#define S_HEIGHT "height"
#define S_FPS "fps"
#define S_BITRATE "bitrate"
#define S_CODEC "codec"
#define S_HDR "hdr"
#define S_HW_DECODE "hw_decode"
#define S_LOW_LATENCY "low_latency"
#define S_PLAY_ON_HOST "play_audio_on_host"
#define S_ONLY_VISIBLE "only_when_visible"
#define S_RECONNECT "reconnect"
#define S_REPLACE_APP "replace_running_app"
#define S_QUIT_APP "quit_app_on_stop"

#define T_(key) obs_module_text(key)

namespace {

// moonlight-common-rust da por perdido un fotograma que tarda más de 100 ms, así que con muy
// pocos FPS el stream nunca se estabiliza.
constexpr int kMinFps = 20;

// Convierte la marca de tiempo del host al reloj de OBS. Usa el menor retraso visto como
// referencia, para que las variaciones de la red no se noten en el ritmo de los fotogramas.
class ClockMap {
public:
	void reset() { *this = ClockMap(); }
	bool isReliable() const { return reliable; }

	uint64_t map(uint64_t remote)
	{
		const int64_t now = (int64_t)os_gettime_ns();
		checkRate(now, (int64_t)remote);
		if (!reliable)
			return (uint64_t)now;
		const int64_t delta = now - (int64_t)remote;
		const int64_t lag = delta - offset;

		if (!valid || lag > kMaxLag) {
			offset = delta;
			valid = true;
		} else if (lag < 0) {
			offset = delta;
		} else {
			// Sigue despacio la deriva entre los relojes de ambos equipos.
			offset += lag / 1024;
		}
		return (uint64_t)((int64_t)remote + offset);
	}

private:
	// Algunos hosts no rellenan bien la marca de tiempo; si no avanza al mismo ritmo que el reloj
	// local, se usa la hora de llegada.
	void checkRate(int64_t now, int64_t remote)
	{
		if (!windowNow) {
			windowNow = now;
			windowRemote = remote;
			return;
		}
		const int64_t local = now - windowNow;
		if (local < 500'000'000)
			return;
		const int64_t advance = remote - windowRemote;
		const bool good = advance > local / 2 && advance < local * 2;
		if (good && !reliable)
			valid = false;
		reliable = good;
		windowNow = now;
		windowRemote = remote;
	}

	static constexpr int64_t kMaxLag = 500'000'000;
	int64_t windowNow = 0, windowRemote = 0;
	bool reliable = true;
	int64_t offset = 0;
	bool valid = false;
};

struct VideoItem {
	bool isSetup = false;
	ml_video_setup setup{};
	bool hardware = false;

	std::vector<uint8_t> data;
	bool keyframe = false;
	uint64_t timestamp = 0;
};

std::string identityDir()
{
	char *path = obs_module_config_path("");
	std::string result = path ? path : "";
	bfree(path);
	return result;
}

// "Clave" o "Clave\ndetalle" -> texto traducido
std::string describe(const std::string &text)
{
	const size_t split = text.find('\n');
	std::string result = T_(text.substr(0, split).c_str());
	if (split != std::string::npos && split + 1 < text.size())
		result += " (" + text.substr(split + 1) + ")";
	return result;
}

const char *codecName(uint32_t codec)
{
	switch (codec) {
	case ML_CODEC_H265:
		return "H.265";
	case ML_CODEC_AV1:
		return "AV1";
	default:
		return "H.264";
	}
}

class SunshineSource {
public:
	SunshineSource(obs_data_t *settings, obs_source_t *source) : source(source)
	{
		ml_callbacks callbacks{};
		callbacks.user = this;
		callbacks.event = [](void *p, uint32_t event, const char *text) {
			static_cast<SunshineSource *>(p)->onEvent(event, text);
		};
		callbacks.setup = [](void *p, const ml_video_setup *video, const ml_audio_setup *audio) {
			static_cast<SunshineSource *>(p)->onSetup(*video, *audio);
		};
		callbacks.video = [](void *p, const uint8_t *data, size_t size, bool key, uint64_t ts,
				     uint32_t index, uint32_t hostLatency) {
			static_cast<SunshineSource *>(p)->onVideo(data, size, key, ts, index, hostLatency);
		};
		callbacks.audio = [](void *p, const uint8_t *data, size_t size, uint64_t ts) {
			static_cast<SunshineSource *>(p)->onAudio(data, size, ts);
		};
		session = ml_session_create(identityDir().c_str(), &callbacks);
		videoThread = std::thread([this] { videoLoop(); });
		update(settings);
	}

	~SunshineSource()
	{
		// Primero el hilo de vídeo, porque usa la sesión para pedir fotogramas clave.
		{
			std::lock_guard lock(queueMutex);
			stopping = true;
		}
		queueReady.notify_one();
		videoThread.join();
		ml_session_destroy(session);
		logStats();
	}

	void update(obs_data_t *settings)
	{
		obs_source_set_async_unbuffered(source, obs_data_get_bool(settings, S_LOW_LATENCY));

		const bool wantHardware = obs_data_get_bool(settings, S_HW_DECODE);
		const bool decoderChanged = hardware.exchange(wantHardware) != wantHardware;

		apply(settings);
		if (decoderChanged && session)
			ml_session_reconnect(session);
	}

	// OBS ya eligió el fotograma de este refresco: si se entregó alguno nuevo, lo muestra.
	void tick()
	{
		const uint32_t now = delivered;
		if (now != lastTickDelivered)
			shown++;
		lastTickDelivered = now;
	}

	void visibilityChanged()
	{
		obs_data_t *settings = obs_source_get_settings(source);
		if (obs_data_get_bool(settings, S_ONLY_VISIBLE))
			apply(settings);
		obs_data_release(settings);
	}

	obs_properties_t *properties();

private:
	void apply(obs_data_t *settings)
	{
		if (!session)
			return;
		if (obs_data_get_bool(settings, S_ONLY_VISIBLE) && !obs_source_showing(source)) {
			ml_session_set_config(session, nullptr);
			return;
		}

		ml_config config{};
		config.address = obs_data_get_string(settings, S_ADDRESS);
		config.port = (uint16_t)obs_data_get_int(settings, S_PORT);
		config.app = obs_data_get_string(settings, S_APP);
		resolution(settings, config.width, config.height);
		config.fps = (uint32_t)std::max(obs_data_get_int(settings, S_FPS), (long long)kMinFps);
		config.bitrate_kbps = (uint32_t)obs_data_get_int(settings, S_BITRATE);
		config.codec = (uint32_t)obs_data_get_int(settings, S_CODEC);
		// Varias porciones por fotograma permiten repartir la decodificación por software.
		config.slices = obs_data_get_bool(settings, S_HW_DECODE) ? 1 : 4;
		config.hdr = obs_data_get_bool(settings, S_HDR);
		config.play_audio_on_host = obs_data_get_bool(settings, S_PLAY_ON_HOST);
		config.replace_running_app = obs_data_get_bool(settings, S_REPLACE_APP);
		config.quit_app_on_stop = obs_data_get_bool(settings, S_QUIT_APP);
		config.reconnect = obs_data_get_bool(settings, S_RECONNECT);
		ml_session_set_config(session, &config);
	}

	static void resolution(obs_data_t *settings, uint32_t &width, uint32_t &height)
	{
		const std::string preset = obs_data_get_string(settings, S_RESOLUTION);
		unsigned w = 0, h = 0;
		obs_video_info ovi{};

		if (preset == "canvas" && obs_get_video_info(&ovi)) {
			w = ovi.base_width;
			h = ovi.base_height;
		} else if (sscanf(preset.c_str(), "%ux%u", &w, &h) != 2) {
			w = (unsigned)obs_data_get_int(settings, S_WIDTH);
			h = (unsigned)obs_data_get_int(settings, S_HEIGHT);
		}
		// Los codificadores exigen dimensiones pares.
		width = std::max(w & ~1u, 2u);
		height = std::max(h & ~1u, 2u);
	}

	// ---- Avisos del núcleo ----

	void onEvent(uint32_t event, const char *text)
	{
		{
			std::lock_guard lock(statusMutex);
			switch (event) {
			case ML_EVENT_PAIR_OK:
				pin.clear();
				pairMessage = T_("Pair.Ok");
				pairFailed = false;
				break;
			case ML_EVENT_PAIR_FAILED:
				pin.clear();
				pairMessage = std::string(T_("Pair.Failed")) + ": " + describe(text);
				pairFailed = true;
				break;
			case ML_EVENT_APPS: {
				std::vector<std::string> next;
				const std::string all = text;
				for (size_t pos = 0; pos < all.size();) {
					size_t end = std::min(all.find('\n', pos), all.size());
					if (end > pos)
						next.push_back(all.substr(pos, end - pos));
					pos = end + 1;
				}
				appsMessage.clear();
				if (next == apps)
					return;
				apps = std::move(next);
				break;
			}
			case ML_EVENT_APPS_FAILED:
				appsMessage = describe(text);
				break;
			default:
				if (state == event && stateText == text)
					return;
				state = event;
				stateText = text;
			}
		}

		if (event == ML_EVENT_IDLE || event == ML_EVENT_ERROR) {
			logStats();
			obs_source_output_video(source, nullptr);
		}
		// Refresca la ventana de propiedades si está abierta.
		obs_source_update_properties(source);
	}

	// Un resumen cada 10 s y otro al terminar, para ver en qué punto se pierden los fotogramas:
	// el host (enviados), la red (recibidos), la decodificación o el refresco de OBS (mostrados).
	void countReceived(uint32_t index, uint32_t hostLatency)
	{
		const uint64_t now = os_gettime_ns();
		if (stats.received && now - stats.start >= 10'000'000'000)
			logStats();
		if (!stats.received) {
			stats = Stats{};
			stats.start = now;
			stats.firstIndex = index;
			delivered = shown = 0;
			decodeUs = 0;
		} else {
			stats.maxGap = std::max(stats.maxGap, now - stats.last);
		}
		stats.last = now;
		stats.lastIndex = index;
		stats.hostLatencyUs += hostLatency;
		stats.maxHostLatencyUs = std::max(stats.maxHostLatencyUs, hostLatency);
		stats.received++;
	}

	void logStats()
	{
		const double seconds = (double)(stats.last - stats.start) / 1e9;
		if (stats.received > 1 && seconds > 0.5) {
			const uint32_t out = delivered;
			receivedFps = (float)((stats.received - 1) / seconds);
			shownFps = (float)(shown / seconds);
			blog(LOG_INFO,
			     "[moonlight-source] %.0f s, fps: enviados por el host %.1f, recibidos %.1f, decodificados %.1f, "
			     "mostrados en OBS %.1f | mayor pausa %.0f ms | captura y codificación del host %.1f ms "
			     "(máx %.1f) | decodificación %.1f ms%s",
			     seconds, (stats.lastIndex - stats.firstIndex) / seconds, receivedFps.load(), out / seconds,
			     shownFps.load(), (double)stats.maxGap / 1e6,
			     (double)stats.hostLatencyUs / stats.received / 1e3, stats.maxHostLatencyUs / 1e3,
			     out ? (double)decodeUs / out / 1e3 : 0.0,
			     videoClock.isReliable() ? "" : " | marcas de tiempo del host no fiables");
		}
		stats = Stats{};
	}

	void onSetup(const ml_video_setup &video, const ml_audio_setup &audio)
	{
		logStats();
		receivedFps = shownFps = 0;
		videoClock.reset();
		audioClock.reset();
		if (!audioDecoder.open(audio))
			blog(LOG_ERROR, "[moonlight-source] no se pudo abrir el decodificador de audio");

		VideoItem item;
		item.isSetup = true;
		item.setup = video;
		item.hardware = hardware;
		{
			std::lock_guard lock(queueMutex);
			queue.clear();
			queue.push_back(std::move(item));
			waitingForKey = true;
			decoderReady = false;
		}
		{
			std::lock_guard lock(statusMutex);
			videoSetup = video;
			decoderFailed = false;
		}
		queueReady.notify_one();
	}

	void onVideo(const uint8_t *data, size_t size, bool key, uint64_t remoteTs, uint32_t index,
		     uint32_t hostLatency)
	{
		const uint64_t ts = videoClock.map(remoteTs);
		countReceived(index, hostLatency);
		bool requestKey = false;
		{
			std::lock_guard lock(queueMutex);
			if (!decoderReady)
				return; // al terminar de abrirse pedirá un fotograma clave
			const size_t limit = 30;
			if (queue.size() >= limit) {
				// El decodificador no da abasto: descartar y seguir desde un fotograma clave.
				blog(LOG_WARNING, "[moonlight-source] decodificación lenta, se descartan %u fotogramas",
				     (unsigned)queue.size());
				queue.clear();
				waitingForKey = true;
			}
			if (waitingForKey && !key) {
				requestKey = true;
			} else {
				waitingForKey = false;
				VideoItem item;
				item.data.assign(data, data + size);
				item.keyframe = key;
				item.timestamp = ts;
				queue.push_back(std::move(item));
			}
		}
		if (requestKey)
			ml_session_request_idr(session);
		else
			queueReady.notify_one();
	}

	void onAudio(const uint8_t *data, size_t size, uint64_t remoteTs)
	{
		const uint64_t ts = audioClock.map(remoteTs);
		audioDecoder.decode(data, size, (int64_t)ts, [this](const AVFrame &frame) {
			obs_source_audio audio{};
			const int channels = frame.ch_layout.nb_channels;
			const bool planar = av_sample_fmt_is_planar((AVSampleFormat)frame.format);
			for (int i = 0; i < (planar ? std::min(channels, (int)MAX_AV_PLANES) : 1); i++)
				audio.data[i] = frame.extended_data[i];

			switch (frame.format) {
			case AV_SAMPLE_FMT_FLTP:
				audio.format = AUDIO_FORMAT_FLOAT_PLANAR;
				break;
			case AV_SAMPLE_FMT_FLT:
				audio.format = AUDIO_FORMAT_FLOAT;
				break;
			case AV_SAMPLE_FMT_S16:
				audio.format = AUDIO_FORMAT_16BIT;
				break;
			default:
				return;
			}
			audio.speakers = channels == 1 ? SPEAKERS_MONO : SPEAKERS_STEREO;
			audio.frames = (uint32_t)frame.nb_samples;
			audio.samples_per_sec = (uint32_t)frame.sample_rate;
			audio.timestamp = (uint64_t)frame.pts;
			obs_source_output_audio(source, &audio);
		});
	}

	// ---- Hilo de vídeo ----

	void videoLoop()
	{
		os_set_thread_name("moonlight-source: video");
		ml_video_setup setup{};
		bool needKey = false;

		for (;;) {
			VideoItem item;
			{
				std::unique_lock lock(queueMutex);
				queueReady.wait(lock, [this] { return stopping || !queue.empty(); });
				if (stopping)
					return;
				item = std::move(queue.front());
				queue.pop_front();
			}

			if (item.isSetup) {
				setup = item.setup;
				needKey = true;
				openVideo(setup, item.hardware);
				{
					std::lock_guard lock(queueMutex);
					// Si entretanto empezó otro stream, su propia apertura lo activará.
					decoderReady = queue.empty();
				}
				ml_session_request_idr(session);
				continue;
			}
			if (!videoDecoder.isOpen())
				continue;
			if (needKey && !item.keyframe) {
				ml_session_request_idr(session);
				continue;
			}
			needKey = false;

			const uint64_t decodeStart = os_gettime_ns();
			const DecodeResult result =
				videoDecoder.decode(item.data.data(), item.data.size(), (int64_t)item.timestamp,
						    [this](const AVFrame &frame) { outputVideo(frame); });
			decodeUs += (os_gettime_ns() - decodeStart) / 1000;
			if (result == DecodeResult::Ok)
				continue;

			if (videoDecoder.hardwareActive()) {
				blog(LOG_WARNING, "[moonlight-source] falló la decodificación por hardware, "
						  "se continúa por software");
				openVideo(setup, false);
			}
			needKey = true;
			ml_session_request_idr(session);
		}
	}

	void openVideo(const ml_video_setup &setup, bool wantHardware)
	{
		const bool ok = videoDecoder.open(setup.codec, wantHardware);
		if (!ok)
			blog(LOG_ERROR, "[moonlight-source] no hay decodificador para %s", codecName(setup.codec));
		else
			blog(LOG_INFO, "[moonlight-source] decodificador %s por %s", codecName(setup.codec),
			     videoDecoder.hardwareActive() ? "hardware" : "software");
		std::lock_guard lock(statusMutex);
		decoderFailed = !ok;
		usingHardware = ok && videoDecoder.hardwareActive();
	}

	void outputVideo(const AVFrame &frame)
	{
		obs_source_frame out{};
		switch (frame.format) {
		case AV_PIX_FMT_NV12:
			out.format = VIDEO_FORMAT_NV12;
			break;
		case AV_PIX_FMT_P010LE:
			out.format = VIDEO_FORMAT_P010;
			break;
		case AV_PIX_FMT_YUV420P:
		case AV_PIX_FMT_YUVJ420P:
			out.format = VIDEO_FORMAT_I420;
			break;
		case AV_PIX_FMT_YUV420P10LE:
			out.format = VIDEO_FORMAT_I010;
			break;
		default:
			if (lastBadFormat != frame.format)
				blog(LOG_ERROR, "[moonlight-source] formato de imagen no admitido: %d", frame.format);
			lastBadFormat = frame.format;
			return;
		}

		video_colorspace space = VIDEO_CS_709;
		if (frame.color_trc == AVCOL_TRC_SMPTE2084) {
			space = VIDEO_CS_2100_PQ;
			out.trc = VIDEO_TRC_PQ;
			out.max_luminance = 1000;
		} else if (frame.color_trc == AVCOL_TRC_ARIB_STD_B67) {
			space = VIDEO_CS_2100_HLG;
			out.trc = VIDEO_TRC_HLG;
			out.max_luminance = 1000;
		} else if (frame.colorspace == AVCOL_SPC_SMPTE170M || frame.colorspace == AVCOL_SPC_BT470BG) {
			space = VIDEO_CS_601;
		}
		out.full_range = frame.color_range == AVCOL_RANGE_JPEG;
		video_format_get_parameters_for_format(space, out.full_range ? VIDEO_RANGE_FULL : VIDEO_RANGE_PARTIAL,
						       out.format, out.color_matrix, out.color_range_min,
						       out.color_range_max);

		for (int i = 0; i < 4 && frame.data[i]; i++) {
			out.data[i] = frame.data[i];
			out.linesize[i] = (uint32_t)frame.linesize[i];
		}
		out.width = (uint32_t)frame.width;
		out.height = (uint32_t)frame.height;
		out.timestamp = (uint64_t)frame.pts;
		obs_source_output_video(source, &out);
		delivered++;

		if (!usingHardware.load() != !videoDecoder.hardwareActive())
			usingHardware = videoDecoder.hardwareActive();
	}

	// ---- Ventana de propiedades ----

	std::string fpsText() const
	{
		if (receivedFps <= 0)
			return "";
		char text[256];
		snprintf(text, sizeof text, T_("Status.Fps"), receivedFps.load(), shownFps.load());
		return std::string("\n") + text;
	}

	std::string statusText(obs_text_info_type &type)
	{
		std::lock_guard lock(statusMutex);
		type = OBS_TEXT_INFO_NORMAL;
		switch (state) {
		case ML_EVENT_CONNECTING:
			return T_("Status.Connecting");
		case ML_EVENT_CONNECTED:
			if (decoderFailed) {
				type = OBS_TEXT_INFO_ERROR;
				return T_("Error.NoDecoder");
			}
			return std::string(T_("Status.Connected")) + ": " + std::to_string(videoSetup.width) + "x" +
			       std::to_string(videoSetup.height) + " @ " + std::to_string(videoSetup.fps) + ", " +
			       codecName(videoSetup.codec) + (videoSetup.ten_bit ? " 10-bit" : "") + ", " +
			       T_(usingHardware ? "Status.Hardware" : "Status.Software") + fpsText();
		case ML_EVENT_ERROR:
			type = OBS_TEXT_INFO_ERROR;
			return describe(stateText);
		default:
			return T_("Status.Idle");
		}
	}

	bool startPairing()
	{
		obs_data_t *settings = obs_source_get_settings(source);
		const std::string address = obs_data_get_string(settings, S_ADDRESS);
		const uint16_t port = (uint16_t)obs_data_get_int(settings, S_PORT);
		obs_data_release(settings);

		char digits[5] = {};
		const bool started = session && !address.empty() &&
				     ml_session_pair(session, address.c_str(), port, digits);
		std::lock_guard lock(statusMutex);
		pairFailed = !started;
		pin = started ? digits : "";
		pairMessage = address.empty() ? T_("Pair.NoAddress") : "";
		pinUrl = "https://" + address + ":" + std::to_string(port + 1) + "/pin";
		return true;
	}

	bool refreshApps()
	{
		obs_data_t *settings = obs_source_get_settings(source);
		if (session)
			ml_session_list_apps(session, obs_data_get_string(settings, S_ADDRESS),
					     (uint16_t)obs_data_get_int(settings, S_PORT));
		obs_data_release(settings);
		return false;
	}

	obs_source_t *source;
	ml_session *session = nullptr;
	std::atomic<bool> hardware{true};

	struct Stats { // solo lo toca el hilo del núcleo
		uint64_t start = 0, last = 0, maxGap = 0, hostLatencyUs = 0;
		uint32_t received = 0, firstIndex = 0, lastIndex = 0, maxHostLatencyUs = 0;
	} stats;
	std::atomic<uint32_t> delivered{0}, shown{0};
	std::atomic<uint64_t> decodeUs{0};
	std::atomic<float> receivedFps{0}, shownFps{0};
	uint32_t lastTickDelivered = 0;

	std::thread videoThread;
	std::mutex queueMutex;
	std::condition_variable queueReady;
	std::deque<VideoItem> queue;
	bool waitingForKey = true;
	bool decoderReady = false;
	bool stopping = false;
	VideoDecoder videoDecoder;
	int lastBadFormat = -1;

	AudioDecoder audioDecoder;
	ClockMap videoClock, audioClock;

	std::mutex statusMutex;
	uint32_t state = ML_EVENT_IDLE;
	std::string stateText;
	ml_video_setup videoSetup{};
	std::atomic<bool> usingHardware{false};
	bool decoderFailed = false;
	std::string pin, pinUrl, pairMessage, appsMessage;
	bool pairFailed = false;
	std::vector<std::string> apps;
};

bool resolutionModified(obs_properties_t *props, obs_property_t *, obs_data_t *settings)
{
	const bool custom = strcmp(obs_data_get_string(settings, S_RESOLUTION), "custom") == 0;
	obs_property_set_visible(obs_properties_get(props, S_WIDTH), custom);
	obs_property_set_visible(obs_properties_get(props, S_HEIGHT), custom);
	return true;
}

obs_properties_t *SunshineSource::properties()
{
	obs_properties_t *props = obs_properties_create();
	obs_property_t *p;

	obs_text_info_type type;
	const std::string status = statusText(type);
	p = obs_properties_add_text(props, "status", status.c_str(), OBS_TEXT_INFO);
	obs_property_text_set_info_type(p, type);

	// --- Host ---
	obs_properties_t *host = obs_properties_create();
	p = obs_properties_add_text(host, S_ADDRESS, T_("Address"), OBS_TEXT_DEFAULT);
	obs_property_set_long_description(p, T_("Address.Help"));
	obs_properties_add_int(host, S_PORT, T_("Port"), 1, 65534, 1);

	obs_properties_add_button2(
		host, "pair", T_("Pair"),
		[](obs_properties_t *, obs_property_t *, void *data) {
			auto *self = static_cast<SunshineSource *>(data);
			self->startPairing();
			obs_source_update_properties(self->source);
			return false;
		},
		this);

	std::string pairText;
	std::vector<std::string> appNames;
	std::string appsError;
	{
		std::lock_guard lock(statusMutex);
		type = OBS_TEXT_INFO_NORMAL;
		if (!pin.empty()) {
			pairText = std::string(T_("Pair.Enter")) + "\nPIN: " + pin + "\n" + pinUrl;
			type = OBS_TEXT_INFO_WARNING;
		} else if (!pairMessage.empty()) {
			pairText = pairMessage;
			if (pairFailed)
				type = OBS_TEXT_INFO_ERROR;
		}
		appNames = apps;
		appsError = appsMessage;
	}
	if (!pairText.empty()) {
		p = obs_properties_add_text(host, "pair_info", pairText.c_str(), OBS_TEXT_INFO);
		obs_property_text_set_info_type(p, type);
	}

	p = obs_properties_add_list(host, S_APP, T_("App"), OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_STRING);
	obs_property_list_add_string(p, T_("App.First"), "");
	obs_data_t *settings = obs_source_get_settings(source);
	const std::string current = obs_data_get_string(settings, S_APP);
	obs_data_release(settings);
	if (!current.empty() && std::find(appNames.begin(), appNames.end(), current) == appNames.end())
		appNames.insert(appNames.begin(), current);
	for (const auto &name : appNames)
		obs_property_list_add_string(p, name.c_str(), name.c_str());
	obs_properties_add_button2(
		host, "refresh_apps", T_("App.Refresh"),
		[](obs_properties_t *, obs_property_t *, void *data) {
			return static_cast<SunshineSource *>(data)->refreshApps();
		},
		this);
	if (!appsError.empty()) {
		p = obs_properties_add_text(host, "apps_info", appsError.c_str(), OBS_TEXT_INFO);
		obs_property_text_set_info_type(p, OBS_TEXT_INFO_ERROR);
	}
	obs_properties_add_group(props, "host_group", T_("Group.Host"), OBS_GROUP_NORMAL, host);

	// --- Vídeo y audio ---
	obs_properties_t *video = obs_properties_create();
	p = obs_properties_add_list(video, S_RESOLUTION, T_("Resolution"), OBS_COMBO_TYPE_LIST,
				    OBS_COMBO_FORMAT_STRING);
	obs_property_list_add_string(p, "1280x720 (720p)", "1280x720");
	obs_property_list_add_string(p, "1920x1080 (1080p)", "1920x1080");
	obs_property_list_add_string(p, "2560x1440 (1440p)", "2560x1440");
	obs_property_list_add_string(p, "3840x2160 (4K)", "3840x2160");
	obs_property_list_add_string(p, T_("Resolution.Canvas"), "canvas");
	obs_property_list_add_string(p, T_("Resolution.Custom"), "custom");
	obs_property_set_modified_callback(p, resolutionModified);
	obs_properties_add_int(video, S_WIDTH, T_("Width"), 256, 8192, 2);
	obs_properties_add_int(video, S_HEIGHT, T_("Height"), 144, 8192, 2);
	obs_properties_add_int(video, S_FPS, T_("Fps"), kMinFps, 480, 1);

	p = obs_properties_add_int(video, S_BITRATE, T_("Bitrate"), 500, 500000, 500);
	obs_property_int_set_suffix(p, " kbps");

	p = obs_properties_add_list(video, S_CODEC, T_("Codec"), OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(p, T_("Codec.Auto"), ML_CODEC_AUTO);
	obs_property_list_add_int(p, "H.264", ML_CODEC_H264);
	obs_property_list_add_int(p, "H.265 (HEVC)", ML_CODEC_H265);
	obs_property_list_add_int(p, "AV1", ML_CODEC_AV1);
	obs_property_set_long_description(p, T_("Codec.Help"));

	p = obs_properties_add_bool(video, S_HDR, T_("Hdr"));
	obs_property_set_long_description(p, T_("Hdr.Help"));
	obs_properties_add_bool(video, S_HW_DECODE, T_("HwDecode"));
	p = obs_properties_add_bool(video, S_LOW_LATENCY, T_("LowLatency"));
	obs_property_set_long_description(p, T_("LowLatency.Help"));
	obs_properties_add_bool(video, S_PLAY_ON_HOST, T_("PlayOnHost"));
	obs_properties_add_group(props, "video_group", T_("Group.Stream"), OBS_GROUP_NORMAL, video);

	// --- Conexión ---
	obs_properties_t *connection = obs_properties_create();
	obs_properties_add_bool(connection, S_ONLY_VISIBLE, T_("OnlyWhenVisible"));
	obs_properties_add_bool(connection, S_RECONNECT, T_("Reconnect"));
	obs_properties_add_bool(connection, S_REPLACE_APP, T_("ReplaceApp"));
	obs_properties_add_bool(connection, S_QUIT_APP, T_("QuitApp"));
	obs_properties_add_button2(
		connection, "reconnect_now", T_("ReconnectNow"),
		[](obs_properties_t *, obs_property_t *, void *data) {
			auto *self = static_cast<SunshineSource *>(data);
			if (self->session)
				ml_session_reconnect(self->session);
			return false;
		},
		this);
	obs_properties_add_group(props, "connection_group", T_("Group.Connection"), OBS_GROUP_NORMAL, connection);

	return props;
}

void defaults(obs_data_t *settings)
{
	// Los mismos valores iniciales que moonlight-web-stream.
	obs_data_set_default_string(settings, S_ADDRESS, "");
	obs_data_set_default_int(settings, S_PORT, 47989);
	obs_data_set_default_string(settings, S_APP, "");
	obs_data_set_default_string(settings, S_RESOLUTION, "1920x1080");
	obs_data_set_default_int(settings, S_WIDTH, 1920);
	obs_data_set_default_int(settings, S_HEIGHT, 1080);
	obs_data_set_default_int(settings, S_FPS, 60);
	obs_data_set_default_int(settings, S_BITRATE, 10000);
	obs_data_set_default_int(settings, S_CODEC, ML_CODEC_H264);
	obs_data_set_default_bool(settings, S_HDR, false);
	obs_data_set_default_bool(settings, S_HW_DECODE, true);
	// Sin búfer OBS descarta o repite fotogramas: de 60 fps se ven unos 55.
	obs_data_set_default_bool(settings, S_LOW_LATENCY, false);
	obs_data_set_default_bool(settings, S_PLAY_ON_HOST, false);
	obs_data_set_default_bool(settings, S_ONLY_VISIBLE, false);
	obs_data_set_default_bool(settings, S_RECONNECT, true);
	obs_data_set_default_bool(settings, S_REPLACE_APP, false);
	obs_data_set_default_bool(settings, S_QUIT_APP, false);
}

} // namespace

void registerSunshineSource()
{
	obs_source_info info{};
	info.id = "moonlight_obs_source";
	info.type = OBS_SOURCE_TYPE_INPUT;
	info.output_flags = OBS_SOURCE_ASYNC_VIDEO | OBS_SOURCE_AUDIO | OBS_SOURCE_DO_NOT_DUPLICATE;
	info.icon_type = OBS_ICON_TYPE_DESKTOP_CAPTURE;
	info.get_name = [](void *) { return "Sunshine"; };
	info.create = [](obs_data_t *settings, obs_source_t *source) -> void * {
		return new SunshineSource(settings, source);
	};
	info.destroy = [](void *data) { delete static_cast<SunshineSource *>(data); };
	info.get_defaults = defaults;
	info.get_properties = [](void *data) {
		return data ? static_cast<SunshineSource *>(data)->properties() : obs_properties_create();
	};
	info.update = [](void *data, obs_data_t *settings) { static_cast<SunshineSource *>(data)->update(settings); };
	info.video_tick = [](void *data, float) { static_cast<SunshineSource *>(data)->tick(); };
	info.show = [](void *data) { static_cast<SunshineSource *>(data)->visibilityChanged(); };
	info.hide = [](void *data) { static_cast<SunshineSource *>(data)->visibilityChanged(); };
	obs_register_source(&info);
}
