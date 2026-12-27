#include <obs-module.h>
#include <util/platform.h>

#include <filesystem>
#include <string>

#include "moonlight_core.h"

OBS_DECLARE_MODULE()
OBS_MODULE_USE_DEFAULT_LOCALE("moonlight-source", "en-US")

void registerSunshineSource();

namespace fs = std::filesystem;

// Hasta la 0.1.1 el módulo se llamaba "moonlight-obs": conserva su vinculación con los equipos.
static void importOldPairing(const char *configPath)
{
	std::string text = configPath;
	while (!text.empty() && (text.back() == '/' || text.back() == '\\'))
		text.pop_back();
	const fs::path dir = fs::path(std::u8string(text.begin(), text.end()));
	const fs::path old = dir.parent_path() / "moonlight-obs";
	fs::path partial = dir;
	partial += ".tmp";

	std::error_code err;
	if (fs::exists(dir, err) || !fs::exists(old / "client_key.pem", err))
		return;
	fs::remove_all(partial, err);
	fs::copy(old, partial, fs::copy_options::recursive, err);
	if (!err)
		fs::rename(partial, dir, err);
	if (err)
		blog(LOG_WARNING, "[moonlight-source] no se pudo copiar la vinculación anterior: %s", err.message().c_str());
	else
		blog(LOG_INFO, "[moonlight-source] vinculación copiada de la versión anterior");
}

MODULE_EXPORT const char *obs_module_name(void)
{
	return "Moonlight Source";
}

MODULE_EXPORT const char *obs_module_description(void)
{
	return obs_module_text("Description");
}

bool obs_module_load(void)
{
	ml_set_logger([](uint32_t level, const char *text) {
		const int obsLevel = level == 1 ? LOG_ERROR : level == 2 ? LOG_WARNING : LOG_INFO;
		blog(obsLevel, "[moonlight-source] %s", text);
	});

	if (char *path = obs_module_config_path("")) {
		importOldPairing(path);
		os_mkdirs(path);
		bfree(path);
	}
	registerSunshineSource();
	blog(LOG_INFO, "[moonlight-source] versión %s", PLUGIN_VERSION);
	return true;
}
