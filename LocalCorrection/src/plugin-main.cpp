#include <obs-module.h>
#include <obs-frontend-api.h>
#include <QApplication>
#include "editor-dock.hpp"
#include "local-correction-filter.hpp"

OBS_DECLARE_MODULE()
OBS_MODULE_USE_DEFAULT_LOCALE("local-correction", "ru-RU")

namespace {
lc::EditorDock *editor = nullptr;
void openEditor(void *) {
    if (editor) {
        editor->show();
        editor->raise();
        editor->activateWindow();
    }
}
}

bool obs_module_load(void) {
    lc::registerLocalCorrectionFilter();
    editor = new lc::EditorDock(static_cast<QWidget *>(obs_frontend_get_main_window()));
    if (!obs_frontend_add_dock_by_id("local-correction-editor", "Локальная коррекция", editor)) {
        delete editor;
        editor = nullptr;
        obs_log(LOG_WARNING, "[LocalCorrection] Could not register editor dock.");
    }
    obs_frontend_add_tools_menu_item("Локальная коррекция", openEditor, nullptr);
    obs_log(LOG_INFO, "[LocalCorrection] Independent local correction filter loaded.");
    return true;
}

void obs_module_unload(void) {
    obs_frontend_remove_dock("local-correction-editor");
    editor = nullptr;
    obs_log(LOG_INFO, "[LocalCorrection] Module unloaded.");
}
