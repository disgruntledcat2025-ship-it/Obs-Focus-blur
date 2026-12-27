#include <obs-module.h>
#include "player-filter.hpp"

OBS_DECLARE_MODULE()
OBS_MODULE_USE_DEFAULT_LOCALE("yandex-music-glass", "ru-RU")

bool obs_module_load(void)
{
    ymgp::registerPlayerFilter();
    blog(LOG_INFO, "[YandexMusicGlass] Yandex Music Glass Player filter registered.");
    return true;
}

void obs_module_unload(void)
{
    ymgp::unloadPlayerFilter();
    blog(LOG_INFO, "[YandexMusicGlass] Module unloaded.");
}
