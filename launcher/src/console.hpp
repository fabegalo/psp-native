#pragma once
// What differs between consoles: content, firmware roles, hardware profiles and how
// the project's CLI is invoked. Everything else in the launcher is console-neutral.
#include "entry.hpp"

#include <QJsonObject>
#include <QStringList>
#include <QVariantList>
#include <QVariantMap>
#include <QVector>

namespace nl::console {
QVariantMap brand();
// Keyboard bindings (settings "controls.keys", Windows virtual-key codes), in the order of
// src/host_keyboard.hpp: [{button, vk, name}] with the session's defaults where unset.
QVariantList key_bindings(const QJsonObject& settings);
int qt_key_to_vk(int qt_key); // 0 when the key cannot be bound
QString key_name(int vk);
QStringList scan_suffixes();   // lower case, without the dot
QStringList default_folders(); // relative to the content root, scanned when present
// Executables preparation needs on PATH.
QStringList build_tools(bool configured);
QStringList file_filters();    // file dialog filters (English; the UI translates them)
// Hardware profiles of docs/architecture.md: [{id, name, ram, media, functional, ...}].
QVariantList models();
bool model_functional(const QString& id);
bool model_has_drive(const QString& id);
QString model_update(const QString& id);  // the firmware role of the update the model installs
// Session and preparation settings ("session" object): defaults and accepted values.
QVariantMap session_settings(const QJsonObject& settings);
bool session_setting_valid(const QString& key, const QVariant& value);

// Firmware the user selected for a role, or the first identified one.
const Entry* active_firmware(const QVector<Entry>& entries, const QVariantMap& active, const QString& role);
QVariantList firmware_slots(const QVector<Entry>& entries, const QVariantMap& active, const QString& root);

struct Command {
    QStringList arguments; // after the Python interpreter
    QString error;         // why the entry cannot be prepared or started (English)
};
// mode: "prepare" or "play".
// An XMB request has its own identity, independent of the UMD (which may be absent).
bool flash_available(const QString& flash);
// The usable 6.61 update package (the chosen one first), or empty.
QString system_update(const QVector<Entry>& entries, const QVariantMap& active, const QString& model);
// What the CLI boots: the extracted flash0 ("xmbFlash") or the update it installs ("xmbUpdate").
QString system_source(const QJsonObject& settings);
bool catalogued_umd(const Entry& entry, const QString& data);
bool prepared_umd(const Entry& entry, const QString& data, const QString& root, const QString& optimization);
QString installed_flash(const QString& data, const QVector<Entry>& entries, const QString& model);
Command command(const Entry* entry, const QString& mode, bool xmb, const QJsonObject& settings,
                const QString& root, const QString& data);
// Progress label for one line of CLI output, or empty to keep the current one.
QString stage(const QString& line, const QString& mode);
QString initial_stage(const QString& mode);
// The file name of a program on this host.
QString executable(const QString& name);
} // namespace nl::console
