#include <obs-module.h>
#include <obs-frontend-api.h>
#include <QApplication>
#include <QString>
#include "editor-dock.hpp"
#include "local-correction-filter.hpp"

OBS_DECLARE_MODULE()
OBS_MODULE_USE_DEFAULT_LOCALE("local-correction", "ru-RU")

namespace {
lc::EditorDock *editor = nullptr;

void activateCurrentScene() {
    obs_source_t *scene = obs_frontend_get_current_scene();
    if (!scene) return;
    const char *rawName = obs_source_get_name(scene);
    const QString name = QString::fromUtf8(rawName ? rawName : "");
    obs_source_release(scene);
    lc::setActiveScene(name);
    if (editor) editor->refreshCurrentState();
}

void frontendEvent(enum obs_frontend_event event, void *) {
    if (event == OBS_FRONTEND_EVENT_SCENE_CHANGED)
        activateCurrentScene();
}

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
    obs_frontend_add_event_callback(frontendEvent, nullptr);
    editor = new lc::EditorDock(static_cast<QWidget *>(obs_frontend_get_main_window()));
    if (!obs_frontend_add_dock_by_id("local-correction-editor", "Локальная коррекция", editor)) {
        delete editor;
        editor = nullptr;
        obs_log(LOG_WARNING, "[LocalCorrection] Could not register editor dock.");
    }
    obs_frontend_add_tools_menu_item("Локальная коррекция", openEditor, nullptr);
    activateCurrentScene();
    obs_log(LOG_INFO, "[LocalCorrection] Independent local correction filter loaded.");
    return true;
}

void obs_module_unload(void) {
    obs_frontend_remove_event_callback(frontendEvent, nullptr);
    obs_frontend_remove_dock("local-correction-editor");
    editor = nullptr;
    obs_log(LOG_INFO, "[LocalCorrection] Module unloaded.");
}
