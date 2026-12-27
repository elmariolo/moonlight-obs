// Carga el plugin real en libobs sin interfaz y comprueba lo que entrega la fuente.
// Uso: harness <dll> <datos> <config> <segundos> <captura.ppm> [clave=valor ...]
// "pair=1" pulsa el botón de vincular; "then:clave=valor" cambia un ajuste a mitad de prueba.
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

#include <obs.h>
#include <obs-module.h>
#include <util/platform.h>

static std::mutex mtx;
static uint64_t audioFrames, crossings, lastAudioTs;
static double energy, prev, maxAudioGap;

static void onAudio(void *, obs_source_t *, const audio_data *a, bool)
{
	std::lock_guard l(mtx);
	auto *s = (const float *)a->data[0];
	if (!s)
		return;
	for (uint32_t i = 0; i < a->frames; i++) {
		energy += s[i] * s[i];
		if (prev <= 0 && s[i] > 0)
			crossings++;
		prev = s[i];
	}
	if (lastAudioTs)
		maxAudioGap = std::max(maxAudioGap, std::fabs((double)a->timestamp - (double)lastAudioTs) / 1e6);
	lastAudioTs = a->timestamp;
	audioFrames += a->frames;
}

static void set(obs_data_t *d, const std::string &kv)
{
	auto eq = kv.find('=');
	std::string k = kv.substr(0, eq), v = kv.substr(eq + 1);
	if (v == "true" || v == "false")
		obs_data_set_bool(d, k.c_str(), v == "true");
	else if (!v.empty() && v.find_first_not_of("0123456789") == std::string::npos)
		obs_data_set_int(d, k.c_str(), atoll(v.c_str()));
	else
		obs_data_set_string(d, k.c_str(), v.c_str());
}

static std::string lastStatus;
static void printTexts(obs_source_t *src)
{
	std::string all;
	obs_properties_t *props = obs_source_properties(src);
	for (const char *n : {"status", "pair_info", "apps_info"})
		if (obs_property_t *p = obs_properties_get(props, n))
			all += std::string("  ") + n + ": " + obs_property_description(p) + "\n";
	obs_property_t *apps = obs_properties_get(props, "app");
	all += "  apps:";
	for (size_t i = 0; i < obs_property_list_item_count(apps); i++)
		all += std::string(" [") + obs_property_list_item_name(apps, i) + "]";
	obs_properties_destroy(props);
	if (all != lastStatus)
		printf("%.1fs\n%s\n", os_gettime_ns() / 1e9, all.c_str());
	lastStatus = all;
	fflush(stdout);
}

static void savePpm(const obs_source_frame *f, const char *path)
{
	FILE *out = fopen(path, "wb");
	fprintf(out, "P6\n%u %u\n255\n", f->width, f->height);
	const bool deep = f->format == VIDEO_FORMAT_I010 || f->format == VIDEO_FORMAT_P010;
	const bool semi = f->format == VIDEO_FORMAT_NV12 || f->format == VIDEO_FORMAT_P010;
	auto at = [&](int plane, uint32_t x, uint32_t y) -> float {
		const uint8_t *row = f->data[plane] + y * f->linesize[plane];
		if (!deep)
			return row[x] / 255.f;
		uint16_t v = ((const uint16_t *)row)[x];
		return (f->format == VIDEO_FORMAT_P010 ? v >> 6 : v) / 1023.f;
	};
	for (uint32_t y = 0; y < f->height; y++)
		for (uint32_t x = 0; x < f->width; x++) {
			float v[3] = {at(0, x, y), semi ? at(1, x / 2 * 2, y / 2) : at(1, x / 2, y / 2),
				      semi ? at(1, x / 2 * 2 + 1, y / 2) : at(2, x / 2, y / 2)};
			for (int c = 0; c < 3; c++) {
				const float *m = f->color_matrix + c * 4;
				float r = m[0] * v[0] + m[1] * v[1] + m[2] * v[2] + m[3];
				fputc((int)(std::min(std::max(r, 0.f), 1.f) * 255 + .5f), out);
			}
		}
	fclose(out);
}

int main(int argc, char **argv)
{
	if (argc < 6)
		return 2;
	base_set_log_handler(
		[](int, const char *fmt, va_list args, void *) {
			char buf[4096];
			vsnprintf(buf, sizeof buf, fmt, args);
			if (getenv("HARNESS_ALL") || strstr(buf, "moonlight"))
				printf("  log: %s\n", buf), fflush(stdout);
		},
		nullptr);
	if (!obs_startup("es-ES", argv[3], nullptr))
		return 3;
	obs_audio_info ai{48000, SPEAKERS_STEREO};
	obs_reset_audio(&ai);

	obs_video_info ovi{};
	ovi.graphics_module = "libobs-opengl";
	ovi.fps_num = 60;
	ovi.fps_den = 1;
	ovi.base_width = ovi.output_width = 1280;
	ovi.base_height = ovi.output_height = 720;
	ovi.output_format = VIDEO_FORMAT_NV12;
	ovi.colorspace = VIDEO_CS_709;
	ovi.range = VIDEO_RANGE_PARTIAL;
	ovi.scale_type = OBS_SCALE_BILINEAR;
	int v = obs_reset_video(&ovi);
	if (v != OBS_VIDEO_SUCCESS) {
		printf("sin motor gráfico: %d\n", v);
		return 5;
	}

	obs_module_t *mod = nullptr;
	int r = obs_open_module(&mod, argv[1], argv[2]);
	if (r != MODULE_SUCCESS || !obs_init_module(mod)) {
		printf("el plugin no carga: %d\n", r);
		return 4;
	}

	obs_data_t *settings = obs_data_create();
	std::vector<std::string> later;
	bool pair = false;
	for (int i = 6; i < argc; i++) {
		std::string a = argv[i];
		if (a == "pair=1")
			pair = true;
		else if (a.rfind("then:", 0) == 0)
			later.push_back(a.substr(5));
		else
			set(settings, a);
	}
	obs_source_t *src = obs_source_create("moonlight_obs_source", "prueba", settings, nullptr);
	obs_source_add_audio_capture_callback(src, onAudio, nullptr);
	if (obs_data_get_int(settings, "hidden_test") == 0)
		obs_set_output_source(0, src);
	if (pair) {
		obs_properties_t *p = obs_source_properties(src);
		obs_property_button_clicked(obs_properties_get(p, "pair"), src);
		obs_properties_destroy(p);
	}

	const double seconds = atof(argv[4]);
	const uint64_t start = os_gettime_ns();
	uint64_t lastTs = 0, frames = 0, firstNs = 0, lastNs = 0;
	uint32_t w = 0, h = 0;
	int format = 0;
	double maxGap = 0, ageSum = 0;
	bool saved = false, changed = false;

	while ((os_gettime_ns() - start) / 1e9 < seconds) {
		const double t = (os_gettime_ns() - start) / 1e9;
		if (!changed && !later.empty() && t > seconds / 2) {
			changed = true;
			printf("  -- %llu fotogramas %ux%u; se cambian ajustes\n", (unsigned long long)frames, w, h);
			for (auto &kv : later)
				set(settings, kv);
			obs_source_update(src, settings);
			frames = 0;
			firstNs = lastTs = 0;
			maxGap = ageSum = 0;
		}
		if (obs_source_frame *f = obs_source_get_frame(src)) {
			if (f->timestamp != lastTs) {
				const uint64_t now = os_gettime_ns();
				if (lastTs)
					maxGap = std::max(maxGap, ((double)f->timestamp - (double)lastTs) / 1e6);
				lastTs = f->timestamp;
				if (!firstNs)
					firstNs = now;
				lastNs = now;
				frames++;
				ageSum += ((double)now - (double)f->timestamp) / 1e6;
				w = f->width, h = f->height, format = f->format;
				if (!saved && t > seconds * 0.8 && frames > 5) {
					savePpm(f, argv[5]);
					saved = true;
				}
			}
			obs_source_release_frame(src, f);
		}
		static uint64_t nextText;
		if (os_gettime_ns() > nextText) {
			nextText = os_gettime_ns() + 250000000;
			printTexts(src);
		}
		os_sleep_ms(1);
	}

	const double span = (lastNs - firstNs) / 1e9;
	printf("RESULTADO video: %llu fotogramas, %ux%u, formato %s, %.1f fps, hueco máx %.1f ms, retraso medio %.1f ms\n",
	       (unsigned long long)frames, w, h, get_video_format_name((video_format)format),
	       span > 0 ? (frames - 1) / span : 0, maxGap, frames ? ageSum / frames : 0);
	{
		std::lock_guard l(mtx);
		const double sec = audioFrames / 48000.0;
		printf("RESULTADO audio: %.2f s, rms %.4f, %.1f Hz, hueco máx %.1f ms\n", sec,
		       audioFrames ? std::sqrt(energy / audioFrames) : 0, sec > 0 ? crossings / sec : 0, maxAudioGap);
	}

	obs_source_remove_audio_capture_callback(src, onAudio, nullptr);
	const uint64_t t0 = os_gettime_ns();
	obs_data_release(settings);
	obs_set_output_source(0, nullptr);
	obs_source_release(src);
	obs_wait_for_destroy_queue();
	printf("cierre en %.2f s\n", (os_gettime_ns() - t0) / 1e9);
	obs_shutdown();
	printf("fugas de memoria: %ld\n", bnum_allocs());
	return 0;
}
