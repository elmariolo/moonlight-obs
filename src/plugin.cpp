#include <obs-module.h>
#include <util/platform.h>

#include "moonlight_core.h"

OBS_DECLARE_MODULE()
OBS_MODULE_USE_DEFAULT_LOCALE("moonlight-obs", "en-US")

void registerSunshineSource();

MODULE_EXPORT const char *obs_module_name(void)
{
	return "Moonlight OBS";
}

MODULE_EXPORT const char *obs_module_description(void)
{
	return obs_module_text("Description");
}

bool obs_module_load(void)
{
	ml_set_logger([](uint32_t level, const char *text) {
		const int obsLevel = level == 1 ? LOG_ERROR : level == 2 ? LOG_WARNING : LOG_INFO;
		blog(obsLevel, "[moonlight-obs] %s", text);
	});

	if (char *path = obs_module_config_path("")) {
		os_mkdirs(path);
		bfree(path);
	}
	registerSunshineSource();
	blog(LOG_INFO, "[moonlight-obs] versión %s", PLUGIN_VERSION);
	return true;
}
