// Direct UMD boot and original XMB sessions both use scripts/psp.py.
#include "console.hpp"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QThread>

namespace nl::console {
namespace {
const QString kUpdate = QStringLiteral("system-update");
const QString kGoUpdate = QStringLiteral("system-update-go");  // the PSP Go has its own package

struct Binding { const char* button; int vk; };
// Same names and defaults as the session (src/host_keyboard.hpp KeyMap).
constexpr Binding kKeys[] = {{"Up", 0x26}, {"Down", 0x28}, {"Left", 0x25}, {"Right", 0x27}, {"Cross", 'Z'}, {"Circle", 'X'},
                             {"Square", 'A'}, {"Triangle", 'S'}, {"L", 'Q'}, {"R", 'W'}, {"Start", 0x0d}, {"Select", 0x10},
                             {"AnalogUp", 'I'}, {"AnalogDown", 'K'}, {"AnalogLeft", 'J'}, {"AnalogRight", 'L'}, {"Home", 0x1b}};
const std::pair<int, int> kQtKeys[] = {{Qt::Key_Up, 0x26},     {Qt::Key_Down, 0x28},    {Qt::Key_Left, 0x25},  {Qt::Key_Right, 0x27},
                                       {Qt::Key_Return, 0x0d}, {Qt::Key_Enter, 0x0d},   {Qt::Key_Space, 0x20}, {Qt::Key_Tab, 0x09},
                                       {Qt::Key_Backspace, 0x08}, {Qt::Key_Shift, 0x10}, {Qt::Key_Control, 0x11}, {Qt::Key_Alt, 0x12},
                                       {Qt::Key_Escape, 0x1b}};

const QVariantMap kSessionDefaults{{QStringLiteral("model"), QStringLiteral("psp-1000")},
                                   {QStringLiteral("ge"), QStringLiteral("thread")},
                                   {QStringLiteral("lanes"), QStringLiteral("auto")},
                                   {QStringLiteral("rasterMemory"), QStringLiteral("direct")},
                                   {QStringLiteral("scale"), 2},
                                   {QStringLiteral("volume"), 100},
                                   {QStringLiteral("captures"), false},
                                   {QStringLiteral("xmbPersistent"), true},
                                   {QStringLiteral("xmbSeconds"), 0},
                                   {QStringLiteral("optimization"), QStringLiteral("auto")},
                                   {QStringLiteral("jobs"), QStringLiteral("auto")}};
} // namespace

QVariantList key_bindings(const QJsonObject& settings) {
    const auto saved = settings.value(QStringLiteral("controls")).toObject().value(QStringLiteral("keys")).toObject();
    QVariantList list;
    for (const auto& k : kKeys) {
        const int vk = saved.value(QLatin1String(k.button)).toInt(k.vk);
        list << QVariantMap{{QStringLiteral("button"), QLatin1String(k.button)}, {QStringLiteral("vk"), vk}, {QStringLiteral("name"), key_name(vk)}};
    }
    return list;
}

int qt_key_to_vk(int qt_key) {
    if ((qt_key >= Qt::Key_A && qt_key <= Qt::Key_Z) || (qt_key >= Qt::Key_0 && qt_key <= Qt::Key_9)) return qt_key; // same codes
    // F8 toggles the diagnostic raster lanes in the session window.
    if (qt_key >= Qt::Key_F1 && qt_key <= Qt::Key_F12 && qt_key != Qt::Key_F8) return 0x70 + (qt_key - Qt::Key_F1);
    for (const auto& [qt, vk] : kQtKeys)
        if (qt == qt_key) return vk;
    return 0;
}

QString key_name(int vk) {
    if ((vk >= 'A' && vk <= 'Z') || (vk >= '0' && vk <= '9')) return QString(QChar(vk));
    if (vk >= 0x70 && vk <= 0x7b) return QStringLiteral("F%1").arg(vk - 0x6f);
    switch (vk) {
    case 0x26: return QStringLiteral("↑");
    case 0x28: return QStringLiteral("↓");
    case 0x25: return QStringLiteral("←");
    case 0x27: return QStringLiteral("→");
    case 0x0d: return QStringLiteral("Enter");
    case 0x20: return QStringLiteral("Space");
    case 0x09: return QStringLiteral("Tab");
    case 0x08: return QStringLiteral("Backspace");
    case 0x10: return QStringLiteral("Shift");
    case 0x11: return QStringLiteral("Ctrl");
    case 0x12: return QStringLiteral("Alt");
    case 0x1b: return QStringLiteral("Esc");
    }
    return QStringLiteral("#%1").arg(vk);
}

QVariantMap brand() {
    return {{QStringLiteral("id"), QStringLiteral("psp")},
            {QStringLiteral("name"), QStringLiteral("psp-native")},
            {QStringLiteral("system"), QStringLiteral("PlayStation Portable")},
            {QStringLiteral("tagline"), QStringLiteral("Original PSP software, offline native execution.")},
            {QStringLiteral("firmwarePage"), QStringLiteral("Firmware")},
            {QStringLiteral("contentWord"), QStringLiteral("games")},
            {QStringLiteral("emptyHint"),
             QStringLiteral("Add UMD images (.iso) or homebrew (.pbp, .elf) you own, or a folder of them. "
                            "Drag and drop works too.")},
            {QStringLiteral("searchHint"), QStringLiteral("Search title or product code")},
            {QStringLiteral("repository"), QStringLiteral("https://github.com/fabegalo/psp-native")},
            {QStringLiteral("bannerAspect"), 6.0},
            {QStringLiteral("gameFolder"), QStringLiteral("content/games")},
            {QStringLiteral("evidence"), QStringLiteral("docs/testing.md")},
            {QStringLiteral("usesBuildDir"), false},
            {QStringLiteral("cpu"), QStringLiteral("Allegrex · VFPU · GE")}};
}

QStringList scan_suffixes() { return {QStringLiteral("iso"), QStringLiteral("pbp"), QStringLiteral("elf"), QStringLiteral("prx")}; }
QStringList default_folders() { return {QStringLiteral("content/games"), QStringLiteral("content/homebrew"), QStringLiteral("content/firmware")}; }
QStringList build_tools(bool) {
#ifdef Q_OS_WIN
    return {QStringLiteral("cmake"), QStringLiteral("ninja"), QStringLiteral("cl")};
#else
    return {QStringLiteral("cmake"), QStringLiteral("ninja"), QStringLiteral("clang++")};
#endif
}
QString executable(const QString& name) {
#ifdef Q_OS_WIN
    return name + QStringLiteral(".exe");
#else
    return name;
#endif
}
QStringList file_filters() {
    return {QStringLiteral("PSP games, homebrew and system updates (*.iso *.pbp *.elf *.prx)"), QStringLiteral("All files (*)")};
}

QVariantList models() {
    const auto model = [](const char* id, const char* name, const char* ram, const char* media, bool functional, const char* note) {
        return QVariantMap{{QStringLiteral("id"), QString::fromUtf8(id)}, {QStringLiteral("name"), QString::fromUtf8(name)},
                           {QStringLiteral("ram"), QString::fromUtf8(ram)}, {QStringLiteral("media"), QString::fromUtf8(media)},
                           {QStringLiteral("functional"), functional}, {QStringLiteral("note"), QString::fromUtf8(note)}};
    };
    return {model("psp-1000", "PSP-1000", "32 MiB", "UMD · Memory Stick PRO Duo", true,
                  "Direct UMD boot and original 6.61 XMB."),
            model("psp-2000", "PSP-2000", "64 MiB", "UMD · Memory Stick PRO Duo", true,
                  "Original 6.61 XMB and direct UMD boot with 64 MiB."),
            model("psp-3000", "PSP-3000", "64 MiB", "UMD · Memory Stick PRO Duo · microphone", true,
                  "Original 6.61 XMB and direct UMD boot with 64 MiB; the microphone records silence."),
            model("psp-go", "PSP Go (N1000)", "64 MiB", "System Storage · Memory Stick Micro M2 · Bluetooth", true,
                  "Original 6.61 XMB from the PSP Go's own update. It has no UMD drive, so disc games do not start on it."),
            model("psp-street", "PSP Street (E1000)", "64 MiB", "UMD · Memory Stick PRO Duo", true,
                  "Original 6.61 XMB and direct UMD boot with 64 MiB; no Wi-Fi.")};
}

bool model_functional(const QString& id) {
    for (const auto& value : models())
        if (value.toMap().value(QStringLiteral("id")).toString() == id) return value.toMap().value(QStringLiteral("functional")).toBool();
    return false;
}

bool model_has_drive(const QString& id) { return id != QLatin1String("psp-go"); }
QString model_update(const QString& id) { return model_has_drive(id) ? kUpdate : kGoUpdate; }

QVariantMap session_settings(const QJsonObject& settings) {
    QVariantMap result = kSessionDefaults;
    const auto saved = settings.value(QStringLiteral("session")).toObject().toVariantMap();
    for (auto it = saved.cbegin(); it != saved.cend(); ++it)
        if (session_setting_valid(it.key(), it.value())) result.insert(it.key(), it.value());
    return result;
}

bool session_setting_valid(const QString& key, const QVariant& value) {
    const QString text = value.toString();
    const int number = value.toInt();
    if (key == QLatin1String("model")) return model_functional(text);
    if (key == QLatin1String("ge")) return text == QLatin1String("thread") || text == QLatin1String("sync");
    if (key == QLatin1String("lanes")) return text == QLatin1String("auto") || (QRegularExpression(QStringLiteral("^[1-8]$")).match(text).hasMatch());
    if (key == QLatin1String("rasterMemory")) return text == QLatin1String("direct") || text == QLatin1String("checked");
    if (key == QLatin1String("scale")) return number >= 1 && number <= 4;
    if (key == QLatin1String("volume")) return value.canConvert<int>() && number >= 0 && number <= 100;
    if (key == QLatin1String("captures") || key == QLatin1String("xmbPersistent")) return value.typeId() == QMetaType::Bool;
    if (key == QLatin1String("xmbSeconds")) return QRegularExpression(QStringLiteral("^[0-9]{1,4}$")).match(text).hasMatch() && number <= 3600;
    if (key == QLatin1String("optimization")) return text == QLatin1String("auto") || text == QLatin1String("release") || text == QLatin1String("diagnostic");
    if (key == QLatin1String("jobs")) return text == QLatin1String("auto") || (number >= 1 && number <= 16);
    return false;
}

const Entry* active_firmware(const QVector<Entry>& entries, const QVariantMap& active, const QString& role) {
    const QString chosen = active.value(role).toString();
    const Entry* first = nullptr;
    for (const auto& e : entries) {
        if (e.kind != QLatin1String("firmware") || e.role != role || e.status == QLatin1String("invalid") || e.status == QLatin1String("missing")) continue;
        if (e.id == chosen) return &e;
        if (!first || e.headerTitle > first->headerTitle) first = &e; // newest update version
    }
    return first;
}

QVariantList firmware_slots(const QVector<Entry>& entries, const QVariantMap& active, const QString& root) {
    const auto slot = [&](const QString& role, const QString& title, const QString& description) {
        const Entry* update = active_firmware(entries, active, role);
        int count = 0;
        for (const auto& e : entries) count += e.kind == QLatin1String("firmware") && e.role == role;
        return QVariantMap{
            {QStringLiteral("role"), role},
            {QStringLiteral("title"), title},
            {QStringLiteral("icon"), QStringLiteral("chip")},
            {QStringLiteral("description"), description},
            {QStringLiteral("expected"), QStringLiteral("EBOOT.PBP · DATA.PSAR")},
            {QStringLiteral("requiredFor"), QStringLiteral("PSP menu and games")},
            {QStringLiteral("folder"), QDir::toNativeSeparators(QDir(root).filePath(QStringLiteral("content/firmware")))},
            {QStringLiteral("ready"), update != nullptr},
            {QStringLiteral("optional"), true},
            {QStringLiteral("activeId"), update ? update->id : QString()},
            {QStringLiteral("activePath"), update ? QDir::toNativeSeparators(update->path) : QString()},
            {QStringLiteral("count"), count},
        };
    };
    return {slot(kUpdate, QStringLiteral("PSP system software update"),
                 QStringLiteral("The 6.61 update installs the original PSP system. Your file is only read.")),
            slot(kGoUpdate, QStringLiteral("PSP Go system software update"),
                 QStringLiteral("Only the PSP Go uses this one: its 6.61 update is a separate file."))};
}

// Suggest only an unambiguous installation bound to a known 6.61 update.
// No discovery outside the active CLI data tree, and no settings are written.
QString installed_flash(const QString& data, const QVector<Entry>& entries, const QString& model) {
    static const QRegularExpression digest(QStringLiteral("^[a-fA-F0-9]{64}$"));
    const QDir base(data);
    QStringList profiles{base.absolutePath()};
    for (const auto& dir : base.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot | QDir::NoSymLinks))
        if (!dir.isJunction() && QDir(dir.absoluteFilePath()).exists(QStringLiteral("build/prx-abi.txt")))
            profiles << dir.absoluteFilePath();
    QString candidate;
    for (const auto& update : entries) {
        if (update.kind != QLatin1String("firmware") || update.role != model_update(model) || update.headerTitle != QLatin1String("6.61") ||
            !update.ready() || !digest.match(update.sha256).hasMatch()) continue;
        for (const QString& profile : profiles) {
            const QDir flash(QDir(profile).filePath(QStringLiteral("firmware/%1/F0").arg(update.sha256)));
            if (!flash.exists() || flash.canonicalPath() != flash.absolutePath() ||
                !flash_available(flash.absolutePath())) continue;
            QFile version(flash.filePath(QStringLiteral("vsh/etc/version.txt")));
            if (!version.open(QIODevice::ReadOnly) || !version.readLine(80).startsWith("release:6.61:")) continue;
            if (!candidate.isEmpty() && candidate != flash.absolutePath()) return {};
            candidate = flash.absolutePath();
        }
    }
    return candidate;
}

// This is only a menu filter. psp.py validates the ISO, catalogued module and PRX receipts at launch.
bool catalogued_umd(const Entry& entry, const QString& data) {
    static const QRegularExpression digest(QStringLiteral("^[a-fA-F0-9]{64}$"));
    if (!entry.isDisc() || !digest.match(entry.sha256).hasMatch()) return false;
    QFile catalog(QDir(data).filePath(QStringLiteral("catalog/%1.json").arg(entry.sha256)));
    if (!catalog.open(QIODevice::ReadOnly) || catalog.size() > 1024 * 1024) return false;
    const auto record = QJsonDocument::fromJson(catalog.readAll()).object();
    // umd_game() needs the EBOOT selected by VSH LoadExec. A BOOT.BIN
    // preparation belongs to the direct path even when the disc is in the catalog.
    return record.value(QStringLiteral("sha256")).toString() == entry.sha256 &&
           record.value(QStringLiteral("module")).toObject().value(QStringLiteral("path")).toString() ==
               QLatin1String("PSP_GAME/SYSDIR/EBOOT.BIN");
}

// Match psp.py's canonical PRX identity. Check only at library refresh and insertion,
// never per paint. The supervisor re-hashes the full ISO and every PRX before boot.
bool prepared_umd(const Entry& entry, const QString& data, const QString& root, const QString& optimization) {
    const QFileInfo iso(entry.path);
    if (!entry.isDisc() || !iso.isFile() || entry.size != iso.size() ||
        entry.modified != iso.lastModified().toMSecsSinceEpoch() || !catalogued_umd(entry, data)) return false;
    const auto hash = [](const QString& path) {
        QFile file(path);
        QCryptographicHash digest(QCryptographicHash::Sha256);
        return file.open(QIODevice::ReadOnly) && digest.addData(&file)
            ? QString::fromLatin1(digest.result().toHex()) : QString();
    };
    const auto json = [](const QString& path) {
        QFile file(path);
        if (!file.open(QIODevice::ReadOnly) || file.size() > 1024 * 1024) return QJsonObject{};
        return QJsonDocument::fromJson(file.readAll()).object();
    };
    const QDir profile(data), project(root);
    const auto module = json(profile.filePath(QStringLiteral("catalog/%1.json").arg(entry.sha256)))
                            .value(QStringLiteral("module")).toObject();
    const auto source = module.value(QStringLiteral("sha256")).toString();
    if (source.size() != 64 || hash(module.value(QStringLiteral("local_path")).toString()) != source) return false;
    QFile abi(profile.filePath(QStringLiteral("build/prx-abi.txt")));
    if (!abi.open(QIODevice::ReadOnly) || abi.size() > 512) return false;
    const auto parts = QString::fromUtf8(abi.readAll()).split('|');
    if (parts.size() != 3 || parts.first().size() != 64 ||
        (parts.last() != QLatin1String(".dll") && parts.last() != QLatin1String(".so"))) return false;
    const auto generator = hash(profile.filePath(executable(QStringLiteral("build/external/psprecomp/psp_recomp"))));
    const auto entryHash = hash(project.filePath(QStringLiteral("src/aot_entry.cpp")));
    const auto buildHash = hash(project.filePath(QStringLiteral("CMakeLists.txt")));
    if (generator.isEmpty() || entryHash.isEmpty() || buildHash.isEmpty() ||
        !QFileInfo(profile.filePath(executable(QStringLiteral("build/psp-aot-check")))).isFile()) return false;
    QJsonObject identity{{"abi", 1}, {"version", QStringLiteral(LAUNCHER_VERSION)}, {"core", parts.first()},
                         {"extension", parts.last()}, {"generator", generator}, {"entry", entryHash},
                         {"build", buildHash}, {"fp_model", "strict"}, {"configuration", "Release"},
                         {"source", source}, {"base", "0x08804000"}};
    for (const QString& mode : {QStringLiteral("release"), QStringLiteral("diagnostic")}) {
        if (optimization != QLatin1String("auto") && optimization != mode) continue;
        identity.insert(QStringLiteral("optimization"), mode);
        const auto key = QCryptographicHash::hash(QJsonDocument(identity).toJson(QJsonDocument::Compact),
                                                  QCryptographicHash::Sha256).toHex().left(32);
        const QDir cache(profile.filePath(QStringLiteral("prx/") + QString::fromLatin1(key)));
        const auto receipt = json(cache.filePath(QStringLiteral("receipt.json")));
        const auto artifact = receipt.value(QStringLiteral("artifact_sha256")).toString();
        static const QRegularExpression hex(QStringLiteral("^[a-f0-9]{64}$"));
        if (receipt.value(QStringLiteral("identity")).toObject() == identity && hex.match(artifact).hasMatch() &&
            hash(cache.filePath(artifact + parts.last())) == artifact) return true;
    }
    return false;
}

// flash1's folders come beside flash0 in every extraction; a new console starts from them.
bool flash_available(const QString& flash) {
    return QFileInfo(QDir(flash).filePath(QStringLiteral("../F1"))).isDir() &&
           QDir::isAbsolutePath(flash) && QFileInfo(QDir(flash).filePath(QStringLiteral("vsh/module/vshmain.prx"))).isFile() &&
           QFileInfo(QDir(flash).filePath(QStringLiteral("kd/registry.prx"))).isFile();
}

QString system_update(const QVector<Entry>& entries, const QVariantMap& active, const QString& model) {
    const QString role = model_update(model);
    const QString chosen = active.value(role).toString();
    QString first;
    for (const auto& e : entries) {
        if (e.kind != QLatin1String("firmware") || e.role != role || !e.ready() || !QFileInfo(e.path).isFile()) continue;
        if (e.id == chosen) return e.path;
        if (first.isEmpty()) first = e.path;
    }
    return first;
}

QString system_source(const QJsonObject& settings) {
    const QString flash = settings.value(QStringLiteral("xmbFlash")).toString();
    // A folder of the other package cannot start this model.
    const bool go = QFileInfo(QDir(flash).filePath(QStringLiteral("vsh/etc/index_05g.dat"))).isFile();
    const QString model = session_settings(settings).value(QStringLiteral("model")).toString();
    return flash_available(flash) && go == (model_update(model) == kGoUpdate) ? flash : settings.value(QStringLiteral("xmbUpdate")).toString();
}

Command command(const Entry* entry, const QString& mode, bool xmb, const QJsonObject& settings,
                const QString& root, const QString& data) {
    const QString system = system_source(settings);
    const auto session = session_settings(settings);
    if (xmb) {
        if (entry && !model_has_drive(session.value(QStringLiteral("model")).toString()))
            return {{}, QStringLiteral("The PSP Go has no UMD drive. Choose another PSP model to use a disc.")};
        if (system.isEmpty())
            return {{}, QStringLiteral("Add the PSP 6.61 update file (EBOOT.PBP)")};
        // Preparation inspects the actual disc with the current profile. A previous
        // probe cannot determine what the importer can prepare now.
        if (entry && (!entry->isDisc() || !QFileInfo(entry->path).isFile() ||
                      (mode == QLatin1String("play") && !catalogued_umd(*entry, data))))
            return {{}, QStringLiteral("The UMD or its offline catalog is missing")};
        if (entry && mode == QLatin1String("play") && !entry->viaXmb)
            return {{}, QStringLiteral("Prepare the disc before inserting it")};
    } else if (!entry || entry->isDisc() || entry->kind != QLatin1String("game") || !entry->ready()) {
        return {{}, QStringLiteral("This game cannot be prepared")};
    }
    if (!model_functional(session.value(QStringLiteral("model")).toString()))
        return {{}, QStringLiteral("The selected PSP model is not implemented yet")};
    QStringList args{QDir(root).filePath(QStringLiteral("scripts/psp.py"))};
    if (xmb) {
        args << (mode == QLatin1String("play") ? QStringLiteral("check-prx") : QStringLiteral("prepare-prx"))
             << system << QStringLiteral("--vsh-set");
        if (entry) args << QStringLiteral("--umd") << entry->path;
        if (mode == QLatin1String("play")) {
            args << QStringLiteral("--start-vsh") << QStringLiteral("--seconds") << session.value(QStringLiteral("xmbSeconds")).toString();
            if (session.value(QStringLiteral("xmbPersistent")).toBool()) args << QStringLiteral("--console-state");
        }
    } else {
        args << mode << entry->path;
    }
    args << QStringLiteral("--model") << session.value(QStringLiteral("model")).toString();
    args << QStringLiteral("--optimization") << session.value(QStringLiteral("optimization")).toString();
    const QString jobs = session.value(QStringLiteral("jobs")).toString();
    if (jobs != QLatin1String("auto")) args << QStringLiteral("--jobs") << jobs;
    if (mode == QLatin1String("play")) {
        args << QStringLiteral("--ge") << session.value(QStringLiteral("ge")).toString()
             << QStringLiteral("--lanes") << session.value(QStringLiteral("lanes")).toString()
             << QStringLiteral("--raster-memory") << session.value(QStringLiteral("rasterMemory")).toString()
             << QStringLiteral("--scale") << QString::number(session.value(QStringLiteral("scale")).toInt())
             << QStringLiteral("--volume") << QString::number(session.value(QStringLiteral("volume")).toInt());
        if (session.value(QStringLiteral("captures")).toBool()) args << QStringLiteral("--captures");
        if (settings.value(QStringLiteral("controls")).toObject().contains(QStringLiteral("keys"))) {
            QStringList keys;
            for (const auto& b : key_bindings(settings)) {
                const auto m = b.toMap();
                keys << QStringLiteral("%1=%2").arg(m.value(QStringLiteral("button")).toString()).arg(m.value(QStringLiteral("vk")).toInt());
            }
            args << QStringLiteral("--keymap") << keys.join(QLatin1Char(','));
        }
    }
    return {args, {}};
}

QString initial_stage(const QString& mode) {
    Q_UNUSED(mode)
    return QStringLiteral("Identifying the game");
}

// The CLI announces each step as "Stage: <name>"; Ninja prints [n/m] while compiling.
QString stage(const QString& line, const QString& mode) {
    if (line.startsWith(QLatin1String("Running original VSH threads"))) return QStringLiteral("Running");
    if (line.startsWith(QLatin1String("Stage: "))) return line.mid(7).trimmed();
    if (line.startsWith(QLatin1String("Reusing verified AOT library"))) return QStringLiteral("Reusing the prepared code");
    if (line.startsWith(QLatin1String("Prepared:")))
        return mode == QLatin1String("play") ? QStringLiteral("Starting the session") : QStringLiteral("Prepared");
    return {};
}
} // namespace nl::console
