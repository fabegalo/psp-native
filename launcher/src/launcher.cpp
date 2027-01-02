#include "launcher.hpp"

#include "console.hpp"

#include <QClipboard>
#include <QCryptographicHash>
#include <QCoreApplication>
#include <QDateTime>
#include <QDesktopServices>
#include <QDir>
#include <QDirIterator>
#include <QFileInfo>
#include <QFontDatabase>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLocale>
#include <QRegularExpression>
#include <QSaveFile>
#include <QStandardPaths>
#include <QSysInfo>
#include <QtEndian>

#ifndef Q_OS_WIN
#include <csignal>
#include <sys/types.h>
#endif

namespace nl {
namespace {
constexpr int kLibrarySchema = 1;
constexpr int kProbeBatch = 24;
constexpr int kScanLimit = 20000;
const QString kXmbPrefix = QStringLiteral("xmb:");

qint64 now_ms() { return QDateTime::currentMSecsSinceEpoch(); }

QJsonObject read_json(const QString& path, bool* newer = nullptr, int schema = kLibrarySchema) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return {};
    const auto object = QJsonDocument::fromJson(file.readAll()).object();
    if (newer) *newer = object.value(QStringLiteral("schema")).toInt(schema) > schema;
    return object;
}

bool write_json(const QString& path, const QJsonObject& object) {
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly)) return false;
    file.write(QJsonDocument(object).toJson(QJsonDocument::Indented));
    return file.commit();
}

QString local_path(const QUrl& url) {
    if (url.isLocalFile()) return url.toLocalFile();
    return url.scheme().isEmpty() ? url.toString() : QString();
}
} // namespace

Launcher::Launcher(QString root, QString data_dir, QString python_override, QObject* parent)
    : QObject(parent), root_(std::move(root)), data_dir_(std::move(data_dir)), python_override_(std::move(python_override)) {
    packaged_ = is_package(root_);
    cli_data_ = cli_data_dir(root_);
    games_ = std::make_unique<EntryFilterModel>(&model_);
    recent_ = std::make_unique<EntryFilterModel>(&model_);
    recent_->setSortMode(QStringLiteral("recent"));
    recent_->setLimit(12);
    firmware_ = std::make_unique<EntryFilterModel>(&model_);
    firmware_->setKind(QStringLiteral("firmware"));
    firmware_->setSortMode(QStringLiteral("usable"));
    pool_.setMaxThreadCount(2);
    save_timer_.setSingleShot(true);
    save_timer_.setInterval(400);
    connect(&save_timer_, &QTimer::timeout, this, &Launcher::save_now);
    kill_timer_.setSingleShot(true);
    kill_timer_.setInterval(5000);
    connect(&kill_timer_, &QTimer::timeout, this, [this] { kill_tree(true); });
}

Launcher::~Launcher() {
    pool_.waitForDone();
    if (probe_) probe_->kill();
}

// ---------------------------------------------------------------- persistence

QString Launcher::data_file(const QString& name) const { return QDir(data_dir_).filePath(name); }

void Launcher::initialize() {
    QDir().mkpath(data_dir_);
    settings_ = read_json(data_file(QStringLiteral("settings.json")));
    emit settingsChanged(); // the window already exists with the defaults
    const auto library = read_json(data_file(QStringLiteral("library.json")), &readonly_);
    QVector<Entry> entries;
    QSet<QString> seen;
    for (const auto& value : library.value(QStringLiteral("entries")).toArray()) {
        Entry e = entry_from_json(value.toObject());
        if (e.path.isEmpty() || seen.contains(e.id)) continue;
        seen.insert(e.id);
        entries.push_back(e);
    }
    model_.reset(entries);
    refresh_disc_routes();
    // First start: the project's own content folders, where the README puts files.
    if (!settings_.contains(QStringLiteral("folders"))) {
        QJsonArray folders;
        for (const auto& relative : !automated_ ? console::default_folders() : QStringList{}) {
            const QString folder = QDir(content_root()).filePath(relative);
            if (packaged_) QDir().mkpath(folder); // a package's empty content folders, outside the package
            if (QFileInfo(folder).isDir()) folders.push_back(QDir::cleanPath(folder));
        }
        settings_.insert(QStringLiteral("folders"), folders);
        save_settings();
    }
    loaded_ = true;
    emit loadedChanged();
    changed();
    checkToolchain();
    refresh_files();
    if (scanOnStart() && !folders().isEmpty()) scan(folders(), false);
}

void Launcher::flush() {
    if (save_timer_.isActive()) save_now();
    if (process_ && job_mode_ == QLatin1String("play")) kill_tree(false);
}

void Launcher::schedule_save() { save_timer_.start(); }

void Launcher::save_now() {
    save_timer_.stop();
    if (readonly_) return;
    QJsonArray entries;
    for (const auto& e : model_.entries()) entries.push_back(to_json(e));
    if (!write_json(data_file(QStringLiteral("library.json")),
                    {{QStringLiteral("schema"), kLibrarySchema}, {QStringLiteral("entries"), entries}}))
        emit notify(QStringLiteral("error"), QStringLiteral("The library could not be saved"), data_file(QStringLiteral("library.json")), {});
}

void Launcher::save_settings() {
    settings_.insert(QStringLiteral("schema"), 1);
    write_json(data_file(QStringLiteral("settings.json")), settings_);
}

void Launcher::changed() {
    ++revision_;
    emit revisionChanged();
}

// ---------------------------------------------------------------- importing

void Launcher::importUrls(const QList<QUrl>& urls) {
    QStringList paths;
    for (const auto& url : urls)
        if (const auto path = local_path(url); !path.isEmpty()) paths << path;
    importPaths(paths);
}

void Launcher::importPaths(const QStringList& paths) {
    if (!paths.isEmpty()) scan(paths, true);
}

void Launcher::addFolder(const QUrl& url) {
    const QString folder = QDir::cleanPath(local_path(url));
    if (folder.isEmpty() || !QFileInfo(folder).isDir()) return;
    QStringList list = folders();
    if (!list.contains(folder, Qt::CaseInsensitive)) {
        list << folder;
        settings_.insert(QStringLiteral("folders"), QJsonArray::fromStringList(list));
        save_settings();
        emit settingsChanged();
    }
    scan({folder}, true);
}

void Launcher::removeFolder(const QString& folder) {
    QStringList list = folders();
    list.removeAll(folder);
    settings_.insert(QStringLiteral("folders"), QJsonArray::fromStringList(list));
    save_settings();
    emit settingsChanged();
}

void Launcher::rescan() {
    refresh_disc_routes();
    refresh_files();
    scan(folders(), true);
}

// Bounded recursive walk on a worker thread; the UI thread only applies results.
void Launcher::scan(const QStringList& paths, bool announce) {
    if (paths.isEmpty()) return;
    ++scans_;
    emit activityChanged();
    const QStringList suffixes = console::scan_suffixes();
    pool_.start([this, paths, suffixes, announce] {
        QStringList files, rejected;
        for (const auto& path : paths) {
            const QFileInfo info(path);
            if (info.isFile()) {
                files << info.absoluteFilePath();
                continue;
            }
            if (!info.isDir()) {
                rejected << path;
                continue;
            }
            QDirIterator it(path, QDir::Files | QDir::Readable | QDir::NoDotAndDotDot, QDirIterator::Subdirectories);
            while (it.hasNext() && files.size() < kScanLimit) {
                const QFileInfo file(it.next());
                if (suffixes.contains(file.suffix().toLower())) files << file.absoluteFilePath();
            }
        }
        QMetaObject::invokeMethod(this, [this, files, rejected, announce] {
            --scans_;
            emit activityChanged();
            add_files(files, rejected, announce);
        }, Qt::QueuedConnection);
    });
}

void Launcher::add_files(const QStringList& files, const QStringList& rejected, bool announce) {
    QStringList queue;
    int added = 0, known = 0;
    const QStringList suffixes = console::scan_suffixes();
    for (const auto& path : files) {
        const QFileInfo info(path);
        const QString id = entry_id(path);
        if (const Entry* existing = model_.find(id)) {
            ++known;
            if (existing->status == QLatin1String("missing") || existing->size != info.size() ||
                existing->modified != info.lastModified().toMSecsSinceEpoch())
                queue << id;
            continue;
        }
        Entry e;
        e.id = id;
        e.path = QDir::cleanPath(info.absoluteFilePath());
        e.title = info.completeBaseName();
        e.added = now_ms();
        e.size = info.size();
        e.modified = info.lastModified().toMSecsSinceEpoch();
        model_.upsert(e);
        if (announce && !suffixes.contains(info.suffix().toLower())) transient_.insert(id);
        queue << id;
        ++added;
    }
    if (announce) {
        if (added > 0)
            emit notify(QStringLiteral("success"), QStringLiteral("Added %1 item(s) to the library"),
                        QStringLiteral("Files stay where they are; they are being identified now."), QString::number(added));
        else if (known > 0)
            emit notify(QStringLiteral("info"), QStringLiteral("Already in your library"),
                        QStringLiteral("Changed files are identified again."), {});
        else
            emit notify(QStringLiteral("warning"), QStringLiteral("Nothing to add"),
                        rejected.isEmpty() ? QStringLiteral("No supported files were found.") : rejected.join(QLatin1Char('\n')), {});
    }
    if (added > 0) {
        changed();
        schedule_save();
    }
    queue_probe(queue);
}

// Files that vanished become "missing"; changed ones are identified again.
void Launcher::refresh_files() {
    QStringList queue;
    for (Entry e : model_.entries()) {
        const QFileInfo info(e.path);
        if (!info.isFile()) {
            if (e.status != QLatin1String("missing")) {
                e.status = QStringLiteral("missing");
                e.viaXmb = false;
                model_.upsert(e);
            }
            continue;
        }
        const QString cover = find_cover(e.path).isEmpty() ? icon_cover(e) : find_cover(e.path);
        if (cover != e.cover) {
            e.cover = cover;
            model_.upsert(e);
        }
        if (e.status == QLatin1String("pending") || e.status == QLatin1String("missing") || e.size != info.size() ||
            e.modified != info.lastModified().toMSecsSinceEpoch())
            queue << e.id;
    }
    changed();
    queue_probe(queue);
}

void Launcher::reidentify(const QString& id) { queue_probe({id}); }

// ---------------------------------------------------------------- identification

void Launcher::queue_probe(const QStringList& ids) {
    for (const auto& id : ids) {
        if (probe_pending_.contains(id)) continue;
        const Entry* e = model_.find(id);
        if (!e) continue;
        probe_pending_.insert(id);
        probe_queue_ << e->path;
        if (e->status != QLatin1String("pending")) {
            Entry copy = *e;
            copy.status = QStringLiteral("pending");
            copy.viaXmb = false;
            model_.upsert(copy);
        }
    }
    emit activityChanged();
    pump_probes();
}

void Launcher::pump_probes() {
    if (probe_ || probe_queue_.isEmpty() || !toolchain_.checked) return;
    if (!toolchain_.pythonReady()) {
        // Identification needs the project's importer; keep the entries and say why.
        const QStringList batch = probe_queue_;
        probe_queue_.clear();
        finish_probe_batch(batch, toolchain_.problem);
        return;
    }
    const QStringList batch = probe_queue_.mid(0, kProbeBatch);
    probe_queue_ = probe_queue_.mid(batch.size());
    auto* process = new QProcess(this);
    probe_ = process;
    probe_buffer_.clear();
    configure_child(*process);
    auto env = toolchain_.environment;
    env.insert(QStringLiteral("PYTHONIOENCODING"), QStringLiteral("utf-8"));
    env.insert(QStringLiteral("PYTHONDONTWRITEBYTECODE"), QStringLiteral("1"));
    process->setProcessEnvironment(env);
    process->setWorkingDirectory(root_);
    connect(process, &QProcess::readyReadStandardOutput, this, [this, process] {
        probe_buffer_ += process->readAllStandardOutput();
        qsizetype newline;
        while ((newline = probe_buffer_.indexOf('\n')) >= 0) {
            on_probe_line(QString::fromUtf8(probe_buffer_.left(newline)).trimmed());
            probe_buffer_.remove(0, newline + 1);
        }
    });
    auto timeout = new QTimer(process);
    timeout->setSingleShot(true);
    connect(timeout, &QTimer::timeout, process, &QProcess::kill);
    timeout->start(180000);
    connect(process, &QProcess::finished, this, [this, process, batch] {
        process->deleteLater();
        probe_buffer_ += process->readAllStandardOutput();
        for (const auto& line : QString::fromUtf8(probe_buffer_).split(QLatin1Char('\n')))
            if (!line.trimmed().isEmpty()) on_probe_line(line.trimmed());
        probe_buffer_.clear();
        const QString failure = QString::fromUtf8(process->readAllStandardError()).trimmed().section(QLatin1Char('\n'), -1);
        finish_probe_batch(batch, failure.isEmpty() ? QStringLiteral("The importer did not report this file") : failure);
        probe_ = nullptr;
        pump_probes();
    });
    connect(process, &QProcess::errorOccurred, this, [this, process, batch](QProcess::ProcessError error) {
        if (error != QProcess::FailedToStart) return;
        process->deleteLater();
        finish_probe_batch(batch, QStringLiteral("Python could not be started"));
        probe_ = nullptr;
        pump_probes();
    });
    QStringList arguments = toolchain_.python.mid(1);
    arguments << QDir(root_).filePath(QStringLiteral("launcher/probe.py")) << batch;
    process->start(toolchain_.python.first(), arguments);
}

// Entries of a batch that got no record: identification failed for a stated reason.
void Launcher::finish_probe_batch(const QStringList& batch, const QString& failure) {
    for (const auto& path : batch) {
        const QString id = entry_id(path);
        if (!probe_pending_.remove(id)) continue;
        if (const Entry* e = model_.find(id)) {
            Entry copy = *e;
            copy.status = QStringLiteral("invalid");
            copy.viaXmb = false;
            copy.error = failure;
            model_.upsert(copy);
        }
    }
    if (probe_pending_.isEmpty()) refresh_disc_routes();
    emit activityChanged();
    changed();
    schedule_save();
}

void Launcher::on_probe_line(const QString& line) {
    const auto record = QJsonDocument::fromJson(line.toUtf8()).object();
    const QString path = record.value(QStringLiteral("path")).toString();
    if (path.isEmpty()) return;
    const QString id = entry_id(path);
    probe_pending_.remove(id);
    emit activityChanged();
    const Entry* found = model_.find(id);
    if (!found) return;
    // A file that belongs to another entry (a disc's track) is not listed on its own.
    if (record.value(QStringLiteral("skip")).toBool()) {
        transient_.remove(id);
        model_.remove(id);
        changed();
        schedule_save();
        return;
    }
    Entry e = *found;
    apply_probe(e, record);
    e.viaXmb = false;
    const QFileInfo info(e.path);
    e.size = info.size();
    e.modified = info.lastModified().toMSecsSinceEpoch();
    cache_icon(e, record.value(QStringLiteral("icon")).toObject());
    e.cover = find_cover(e.path).isEmpty() ? icon_cover(e) : find_cover(e.path);
    if (transient_.remove(id) && e.status == QLatin1String("invalid")) {
        model_.remove(id);
        emit notify(QStringLiteral("warning"), QStringLiteral("%1 was not recognized"), e.error, info.fileName());
    } else {
        model_.upsert(e);
    }
    changed();
    schedule_save();
}

QString Launcher::icon_cover(const Entry& e) const {
    const QString path = data_file(QStringLiteral("covers/%1.png").arg(e.sha256));
    return !e.sha256.isEmpty() && QFileInfo::exists(path) ? QUrl::fromLocalFile(path).toString() : QString();
}

// The disc's own ICON0.PNG (an offset and size probe.py read from the ISO directory).
void Launcher::cache_icon(Entry& e, const QJsonObject& icon) {
    const qint64 offset = icon.value(QStringLiteral("offset")).toInteger(-1), size = icon.value(QStringLiteral("size")).toInteger(0);
    if (e.sha256.isEmpty() || offset < 0 || size <= 8 || size > (1 << 20) || !icon_cover(e).isEmpty()) return;
    QFile file(e.path);
    if (!file.open(QIODevice::ReadOnly) || offset + size > file.size() || !file.seek(offset)) return;
    const QByteArray png = file.read(size);
    if (!png.startsWith(QByteArray("\x89PNG\r\n\x1a\n", 8))) return;
    QDir().mkpath(data_file(QStringLiteral("covers")));
    QSaveFile out(data_file(QStringLiteral("covers/%1.png").arg(e.sha256)));
    if (out.open(QIODevice::WriteOnly) && out.write(png) == png.size()) out.commit();
}

// ---------------------------------------------------------------- library edits

void Launcher::removeEntry(const QString& id) {
    if (process_ && (job_entry_ == id || job_entry_ == kXmbPrefix + id)) return;
    if (model_.remove(id)) {
        if (settings_.value(QStringLiteral("drive")).toObject().value(QStringLiteral("id")).toString() == id) {
            settings_.remove(QStringLiteral("drive"));
            save_settings();
        }
        refresh_disc_routes();
        emit entryRemoved(id);
        changed();
        schedule_save();
    }
}

void Launcher::setFavorite(const QString& id, bool favorite) {
    if (const Entry* e = model_.find(id)) {
        Entry copy = *e;
        copy.favorite = favorite;
        model_.upsert(copy);
        changed();
        schedule_save();
    }
}

void Launcher::renameEntry(const QString& id, const QString& title) {
    if (const Entry* e = model_.find(id)) {
        Entry copy = *e;
        copy.customTitle = title.trimmed() == e->title ? QString() : title.trimmed();
        model_.upsert(copy);
        changed();
        schedule_save();
    }
}

QVariantMap Launcher::entry(const QString& id) const {
    const Entry* e = model_.find(id);
    if (!e) return {};
    auto item = e->toMap();
    item.insert(QStringLiteral("status"), e->libraryStatus());
    return item;
}

void Launcher::setActiveFirmware(const QString& role, const QString& id) {
    auto active = settings_.value(QStringLiteral("activeFirmware")).toObject();
    active.insert(role, id);
    settings_.insert(QStringLiteral("activeFirmware"), active);
    save_settings();
    changed();
}

void Launcher::setXmbFlash(const QUrl& folder) {
    const QString flash = local_path(folder);
    if (!QDir::isAbsolutePath(flash) || process_) return;
    settings_.insert(QStringLiteral("xmbFlash"), QDir::cleanPath(flash));
    save_settings();
    refresh_disc_routes();
    changed();
}

void Launcher::refresh_disc_routes() {
    const auto entries = model_.entries();
    if (!settings_.contains(QStringLiteral("xmbFlash"))) detected_flash_ = console::installed_flash(cli_data_, entries, model());
    const QString data = xmb_data();
    for (Entry entry : entries) {
        const bool via = entry.isDisc() && console::prepared_umd(entry, data, root_,
            console::session_settings(settings_).value(QStringLiteral("optimization")).toString());
        if (via == entry.viaXmb) continue;
        entry.viaXmb = via;
        model_.upsert(entry);
    }
}

QString Launcher::launch_target(const QString& id) const {
    const Entry* e = model_.find(id);
    return e && e->isDisc() ? kXmbPrefix + id : id;
}

QJsonObject Launcher::xmb_settings() const {
    auto options = settings_;
    if (!options.contains(QStringLiteral("xmbFlash"))) options.insert(QStringLiteral("xmbFlash"), detected_flash_);
    // Without an extracted flash0 the CLI installs the user's update package before preparing or starting.
    options.insert(QStringLiteral("xmbUpdate"), console::system_update(
        model_.entries(), settings_.value(QStringLiteral("activeFirmware")).toObject().toVariantMap(), model()));
    if (automated_ && !console::session_settings(options).value(QStringLiteral("xmbSeconds")).toInt()) {
        auto session = options.value(QStringLiteral("session")).toObject();
        session.insert(QStringLiteral("xmbSeconds"), 20);
        options.insert(QStringLiteral("session"), session);
    }
    return options;
}

QString Launcher::xmb_data() const {
    // A CLI profile may live one level under the active data directory. Never use
    // a build tree next to arbitrary external firmware as an executable source.
    const QDir base(cli_data_);
    const QString flash = settings_.value(QStringLiteral("xmbFlash")).toString(detected_flash_);
    if (!flash.isEmpty() && base.exists() && QFileInfo(flash).isDir()) {
        const QString relative = QDir(base.canonicalPath()).relativeFilePath(QFileInfo(flash).canonicalFilePath());
        const QStringList parts = relative.split(QLatin1Char('/'));
        if (parts.size() == 4 && parts.at(1) == QLatin1String("firmware") && parts.last() == QLatin1String("F0") &&
            !parts.first().isEmpty() && parts.first() != QLatin1String("..") && QDir::isRelativePath(relative)) {
            const QDir profile(base.filePath(parts.first()));
            if (profile.exists(QStringLiteral("build/prx-abi.txt"))) return profile.absolutePath();
        }
    }
    return cli_data_;
}

QString Launcher::model() const {
    return console::session_settings(settings_).value(QStringLiteral("model")).toString();
}

QString Launcher::insertedDisc() const {
    if (!console::model_has_drive(model())) return {};
    const auto drive = settings_.value(QStringLiteral("drive")).toObject();
    const Entry* disc = model_.find(drive.value(QStringLiteral("id")).toString());
    return disc && disc->isDisc() && disc->viaXmb && disc->sha256 == drive.value(QStringLiteral("sha256")).toString()
        ? disc->id : QString();
}

bool Launcher::insertDisc(const QString& id) {
    if (process_) return false;
    if (id.isEmpty()) {
        settings_.remove(QStringLiteral("drive"));
    } else {
        const Entry* disc = model_.find(id);
        if (!disc || !disc->isDisc() || !disc->viaXmb || !console::prepared_umd(*disc, xmb_data(), root_,
                console::session_settings(settings_).value(QStringLiteral("optimization")).toString())) {
            if (disc && disc->viaXmb) {
                Entry stale = *disc;
                stale.viaXmb = false;
                model_.upsert(stale);
                changed();
            }
            emit notify(QStringLiteral("warning"), QStringLiteral("Cannot start"),
                        QStringLiteral("Prepare the disc before inserting it"), {});
            return false;
        }
        settings_.insert(QStringLiteral("drive"), QJsonObject{{QStringLiteral("id"), id},
                                                            {QStringLiteral("sha256"), disc->sha256}});
    }
    save_settings();
    changed();
    return true;
}

QVariantMap Launcher::xmb() const {
    const QString data = xmb_data();
    QVariantList discs;
    for (const Entry& e : model_.entries())
        if (e.isDisc() && e.viaXmb)
            discs << QVariantMap{{QStringLiteral("id"), kXmbPrefix + e.id}, {QStringLiteral("title"), e.displayTitle()}};
    return {{QStringLiteral("flash"), QDir::toNativeSeparators(console::system_source(xmb_settings()))},
            {QStringLiteral("data"), QDir::toNativeSeparators(data)}, {QStringLiteral("discs"), discs}};
}

// ---------------------------------------------------------------- state for the UI

QVariantMap Launcher::brand() const { return console::brand(); }
QString Launcher::version() const { return QStringLiteral(LAUNCHER_VERSION); }
QString Launcher::platformName() const {
    return QSysInfo::prettyProductName() + QStringLiteral(" · ") + QSysInfo::currentCpuArchitecture();
}
QStringList Launcher::fileFilters() const { return console::file_filters(); }
QString Launcher::monoFamily() const {
    static const QString family = [] {
        const QStringList preferred{QStringLiteral("Cascadia Mono"), QStringLiteral("JetBrains Mono"), QStringLiteral("SF Mono"),
                                    QStringLiteral("Menlo"), QStringLiteral("Consolas"), QStringLiteral("DejaVu Sans Mono")};
        const QStringList available = QFontDatabase::families();
        for (const auto& name : preferred)
            if (available.contains(name)) return name;
        return QFontDatabase::systemFont(QFontDatabase::FixedFont).family();
    }();
    return family;
}

int Launcher::gameCount() const {
    int n = 0;
    for (const auto& e : model_.entries()) n += e.kind == QLatin1String("game");
    return n;
}
int Launcher::readyCount() const {
    int n = 0;
    for (const auto& e : model_.entries()) n += e.kind == QLatin1String("game") && (e.isDisc() ? e.viaXmb : e.ready());
    return n;
}
int Launcher::preparedCount() const {
    int n = 0;
    for (const auto& e : model_.entries()) n += e.kind == QLatin1String("game") && (e.isDisc() ? e.viaXmb : e.preparedAt > 0);
    return n;
}
int Launcher::attentionCount() const {
    int n = 0;
    for (const auto& e : model_.entries())
        n += e.kind == QLatin1String("game") && !(e.isDisc() ? e.viaXmb : e.ready()) && e.status != QLatin1String("pending");
    return n;
}
int Launcher::favoriteCount() const {
    int n = 0;
    for (const auto& e : model_.entries()) n += e.kind == QLatin1String("game") && e.favorite;
    return n;
}

QVariantList Launcher::firmwareSlots() const {
    return console::firmware_slots(model_.entries(), settings_.value(QStringLiteral("activeFirmware")).toObject().toVariantMap(), content_root());
}

bool Launcher::firmwareReady() const {
    for (const auto& slot : firmwareSlots())
        if (!slot.toMap().value(QStringLiteral("ready")).toBool() && !slot.toMap().value(QStringLiteral("optional")).toBool())
            return false;
    return true;
}

QVariantMap Launcher::lastPlayed() const {
    const Entry* best = nullptr;
    for (const auto& e : model_.entries())
        if (e.kind == QLatin1String("game") && e.lastPlayed > 0 && (!best || e.lastPlayed > best->lastPlayed)) best = &e;
    return best ? best->toMap() : QVariantMap{};
}

QVariantMap Launcher::toolchain() const { return toolchain_.toMap(); }

QVariantMap Launcher::actions(const QString& requested) const {
    const QString id = launch_target(requested);
    const auto result = [&id](bool ok, const QString& reason) {
        return QVariantMap{{QStringLiteral("target"), id}, {QStringLiteral("canPrepare"), ok}, {QStringLiteral("canPlay"), ok}, {QStringLiteral("reason"), reason}};
    };
    const bool xmb = id.startsWith(kXmbPrefix);
    const Entry* e = model_.find(xmb ? id.mid(kXmbPrefix.size()) : id);
    if (!e && id != kXmbPrefix) return result(false, QStringLiteral("Not in the library"));
    if (process_ && job_entry_ == id) return result(false, job_mode_ == QLatin1String("play") ? QStringLiteral("The session is running")
                                                                                             : QStringLiteral("Preparing now"));
    if (e && e->status == QLatin1String("pending")) return result(false, QStringLiteral("Still being identified"));
    if (e && e->status == QLatin1String("missing")) return result(false, QStringLiteral("The file is missing: reconnect its drive or remove the entry"));
    if (e && e->status == QLatin1String("invalid")) return result(false, QStringLiteral("The file was not recognized by the importer"));
    if (!xmb && e->status == QLatin1String("unsupported")) {
        if (e->reasonCode == QLatin1String("encrypted-executable"))
            return result(false, QStringLiteral("Direct boot unavailable. Import the UMD into the active console profile first."));
        return result(false, QStringLiteral("This game cannot be prepared"));
    }
    if (xmb && console::system_source(xmb_settings()).isEmpty()) {
        auto state = result(false, QStringLiteral("Add the PSP 6.61 update file (EBOOT.PBP)"));
        state.insert(QStringLiteral("needsFlash"), true);
        return state;
    }
    const auto mode = xmb && e && !e->viaXmb ? QStringLiteral("prepare") : QStringLiteral("play");
    const auto command = console::command(e, mode, xmb, xmb ? xmb_settings() : settings_, root_,
                                          xmb ? xmb_data() : cli_data_);
    if (!command.error.isEmpty()) return result(false, command.error);
    if (!toolchain_.checked || toolchain_checking_) return result(false, QStringLiteral("Checking tools…"));
    if (process_) return result(false, QStringLiteral("Another job is running"));
    // Without build tools only verified, previously prepared modules can start.
    if (xmb && toolchain_.pythonReady()) {
        const bool prepared = QFileInfo(QDir(xmb_data()).filePath(console::executable(QStringLiteral("build/psp-aot-check")))).isFile();
        auto state = result(toolchain_.buildReady(), toolchain_.problem);
        const bool canPlay = e ? e->viaXmb && prepared : prepared || toolchain_.buildReady();
        state.insert(QStringLiteral("canPlay"), canPlay);
        if (canPlay)
            state.insert(QStringLiteral("reason"), QString());
        else if (e && toolchain_.buildReady())
            state.insert(QStringLiteral("reason"), QStringLiteral("Prepare the disc before inserting it"));
        return state;
    }
    if (!toolchain_.buildReady()) return result(false, toolchain_.problem);
    return result(true, {});
}

// ---------------------------------------------------------------- toolchain

void Launcher::checkToolchain() {
    if (toolchain_checking_) {
        toolchain_recheck_ = true;
        return;
    }
    toolchain_checking_ = true;
    emit toolchainChanged();
    emit activityChanged();
    const QString python = python_override_.isEmpty() ? pythonPath() : python_override_;
    const QString dev = devEnvironment();
    const QStringList configured_tools = console::build_tools(QFileInfo::exists(QDir(buildDir()).filePath(QStringLiteral("CMakeCache.txt"))));
    pool_.start([this, python, dev, configured_tools] {
        Toolchain result = detect_toolchain(python, dev, configured_tools, root_);
        QMetaObject::invokeMethod(this, [this, result] {
            toolchain_ = result;
            toolchain_checking_ = false;
            emit toolchainChanged();
            emit activityChanged();
            changed();
            if (toolchain_recheck_) {
                toolchain_recheck_ = false;
                checkToolchain();
                return;
            }
            // Entries that could not be identified without Python get another try.
            QStringList retry;
            for (const auto& e : model_.entries())
                if (e.status == QLatin1String("pending") || (e.status == QLatin1String("invalid") && e.details.isEmpty() &&
                                                             e.error.contains(QLatin1String("Python"))))
                    retry << e.id;
            for (const auto& id : retry) probe_pending_.remove(id);
            probe_queue_.clear();
            queue_probe(retry);
        }, Qt::QueuedConnection);
    });
}

void Launcher::setPythonPath(const QUrl& file) {
    settings_.insert(QStringLiteral("pythonPath"), QDir::toNativeSeparators(local_path(file)));
    save_settings();
    emit settingsChanged();
    checkToolchain();
}

void Launcher::clearPythonPath() {
    settings_.remove(QStringLiteral("pythonPath"));
    save_settings();
    emit settingsChanged();
    checkToolchain();
}

bool Launcher::installTools() {
    if (process_ || !toolchain_.pythonReady()) return false;
    run_job({}, QStringLiteral("Preparation tools"), QStringLiteral("tools"), QStringLiteral("Checking required components"),
            {QDir(root_).filePath(QStringLiteral("scripts/psp.py")), QStringLiteral("tools")}, packaged_ ? cli_data_ : QString());
    return true;
}

// ---------------------------------------------------------------- jobs

// ---------------------------------------------------------------- saves

namespace {
constexpr qint64 kSaveFileLimit = 64, kSaveByteLimit = 64ll << 20;
const QRegularExpression kSaveName(QStringLiteral("^[A-Za-z0-9_-]{1,64}$"));

// PARAM.SFO string values (a PSP save folder's title and detail), bounded.
QVariantMap read_sfo(const QString& path) {
    QFile file(path);
    if (file.size() < 20 || file.size() > 65536 || !file.open(QIODevice::ReadOnly)) return {};
    const QByteArray data = file.readAll();
    const auto u16 = [&](qsizetype at) { return qFromLittleEndian<quint16>(data.constData() + at); };
    const auto u32 = [&](qsizetype at) { return qFromLittleEndian<quint32>(data.constData() + at); };
    if (!data.startsWith(QByteArray("\0PSF", 4))) return {};
    const quint32 keys = u32(8), values = u32(12), count = u32(16);
    if (count > 256 || 20 + count * 16ull > static_cast<quint64>(data.size())) return {};
    QVariantMap result;
    for (quint32 i = 0; i < count; ++i) {
        const qsizetype at = 20 + i * 16;
        const quint64 key = keys + u16(at), value = values + static_cast<quint64>(u32(at + 12)), length = u32(at + 4);
        if (u16(at + 2) != 0x0204 || key >= static_cast<quint64>(data.size()) || value + length > static_cast<quint64>(data.size())) continue;
        const QString name = QString::fromLatin1(data.constData() + key);
        result.insert(name, QString::fromUtf8(data.constData() + value, static_cast<qsizetype>(length)).section(QChar(0), 0, 0).trimmed());
    }
    return result;
}

// Files of a save folder, or empty when it holds links, folders or more than the limits.
QFileInfoList save_files(const QString& folder) {
    const QFileInfoList list = QDir(folder).entryInfoList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System);
    qint64 bytes = 0;
    for (const auto& info : list) {
        if (!info.isFile() || info.isSymLink()) return {};
        bytes += info.size();
    }
    if (list.size() > kSaveFileLimit || bytes > kSaveByteLimit) return {};
    return list;
}

bool copy_files(const QFileInfoList& files, const QString& target) {
    if (!QDir().mkpath(target)) return false;
    for (const auto& info : files)
        if (!QFile::copy(info.absoluteFilePath(), QDir(target).filePath(info.fileName()))) return false;
    return true;
}
} // namespace

QString Launcher::saveRoot() const {
    return QDir::toNativeSeparators(QDir(cli_data_).filePath(
        QStringLiteral("state/%1/ms0/PSP/SAVEDATA").arg(sessionSettings().value(QStringLiteral("model")).toString())));
}

QVariantList Launcher::saves() const {
    QVariantList list;
    const QDir root(saveRoot());
    for (const auto& folder : root.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Time)) {
        const auto sfo = read_sfo(QDir(folder.absoluteFilePath()).filePath(QStringLiteral("PARAM.SFO")));
        qint64 size = 0;
        for (const auto& file : QDir(folder.absoluteFilePath()).entryInfoList(QDir::Files)) size += file.size();
        const QString icon = QDir(folder.absoluteFilePath()).filePath(QStringLiteral("ICON0.PNG"));
        list << QVariantMap{{QStringLiteral("name"), folder.fileName()},
                            {QStringLiteral("title"), sfo.value(QStringLiteral("TITLE"), folder.fileName())},
                            {QStringLiteral("detail"), sfo.value(QStringLiteral("SAVEDATA_TITLE"))},
                            {QStringLiteral("gameId"), sfo.value(QStringLiteral("SAVEDATA_DIRECTORY"), folder.fileName()).toString().left(9)},
                            {QStringLiteral("size"), size},
                            {QStringLiteral("modified"), static_cast<double>(folder.lastModified().toMSecsSinceEpoch())},
                            {QStringLiteral("path"), QDir::toNativeSeparators(folder.absoluteFilePath())},
                            {QStringLiteral("icon"), QFileInfo::exists(icon) ? QUrl::fromLocalFile(icon).toString() : QString()}};
    }
    return list;
}

bool Launcher::exportSave(const QString& name, const QUrl& folder) {
    const QString source = QDir(saveRoot()).filePath(name), target = QDir(local_path(folder)).filePath(name);
    const auto files = kSaveName.match(name).hasMatch() ? save_files(source) : QFileInfoList{};
    if (files.isEmpty() || QFileInfo::exists(target) || !copy_files(files, target)) {
        emit notify(QStringLiteral("error"), QStringLiteral("The save could not be exported"), QDir::toNativeSeparators(target), {});
        return false;
    }
    emit notify(QStringLiteral("success"), QStringLiteral("Save exported"), QDir::toNativeSeparators(target), {});
    return true;
}

bool Launcher::importSave(const QUrl& folder) {
    const auto fail = [this](const QString& title, const QString& message) {
        emit notify(QStringLiteral("error"), title, message, {});
        return false;
    };
    if (process_) return fail(QStringLiteral("Close the running session first"), {});
    const QFileInfo source(local_path(folder));
    const QString name = source.fileName();
    const auto files = save_files(source.absoluteFilePath());
    if (!source.isDir() || !kSaveName.match(name).hasMatch() || files.isEmpty() ||
        read_sfo(QDir(source.absoluteFilePath()).filePath(QStringLiteral("PARAM.SFO"))).isEmpty())
        return fail(QStringLiteral("This is not a PSP save folder"), QStringLiteral("Choose the folder that contains PARAM.SFO."));
    const QString target = QDir(saveRoot()).filePath(name);
    QString backup;
    if (QFileInfo::exists(target)) {
        // The replaced save stays recoverable outside SAVEDATA, where games would list it.
        const QDir backups(QDir(saveRoot()).filePath(QStringLiteral("../../../save-backups")));
        backup = QDir::cleanPath(backups.filePath(name + QDateTime::currentDateTime().toString(QStringLiteral(".yyyyMMdd-HHmmss"))));
        if (!QDir().mkpath(backups.absolutePath()) || !QDir().rename(target, backup))
            return fail(QStringLiteral("The current save could not be backed up"), QDir::toNativeSeparators(backup));
    }
    if (!copy_files(files, target)) {
        QDir(target).removeRecursively();
        if (!backup.isEmpty()) QDir().rename(backup, target);
        return fail(QStringLiteral("The save could not be imported"), QDir::toNativeSeparators(target));
    }
    emit notify(QStringLiteral("success"), QStringLiteral("Save imported"),
                backup.isEmpty() ? QDir::toNativeSeparators(target) : QDir::toNativeSeparators(backup), {});
    changed();
    return true;
}

bool Launcher::prepare(const QString& id) { return start_job(id, QStringLiteral("prepare")); }
bool Launcher::play(const QString& id) { return start_job(id, QStringLiteral("play")); }

bool Launcher::start_job(const QString& requested, const QString& mode) {
    const QString id = launch_target(requested);
    const auto state = actions(id);
    const Entry* e = model_.find(id);
    if (!state.value(mode == QLatin1String("play") ? QStringLiteral("canPlay") : QStringLiteral("canPrepare")).toBool()) {
        emit notify(QStringLiteral("warning"), QStringLiteral("Cannot start"), state.value(QStringLiteral("reason")).toString(), {});
        return false;
    }
    const bool xmb = id.startsWith(kXmbPrefix);
    const Entry* disc = xmb ? model_.find(id.mid(kXmbPrefix.size())) : e;
    const QString data = xmb ? xmb_data() : cli_data_;
    auto command = console::command(disc, mode, xmb, xmb ? xmb_settings() : settings_, root_, data);
    if (xmb && !disc && mode == QLatin1String("play") && toolchain_.buildReady())
        command.arguments << QStringLiteral("--prepare-missing");
    if (!command.error.isEmpty()) {
        emit notify(QStringLiteral("warning"), QStringLiteral("Cannot start"), command.error, {});
        return false;
    }
    const QString title = xmb ? QStringLiteral("XMB 6.61") + (disc ? QStringLiteral(" · ") + disc->displayTitle() : QString()) : e->displayTitle();  // before the update below moves the entries
    if (!xmb && mode == QLatin1String("play")) {
        Entry copy = *e;
        copy.lastPlayed = now_ms();
        ++copy.playCount;
        model_.upsert(copy);
        schedule_save();
    }
    run_job(id, title, mode, xmb ? QStringLiteral("Verifying XMB modules") : console::initial_stage(mode),
            command.arguments, packaged_ || xmb ? data : QString());
    return true;
}

void Launcher::run_job(const QString& id, const QString& title, const QString& mode, const QString& stage,
                       const QStringList& arguments, const QString& data) {
    auto* process = new QProcess(this);
    process_ = process;
    configure_child(*process);
    auto env = toolchain_.environment;
    env.insert(QStringLiteral("PYTHONUNBUFFERED"), QStringLiteral("1"));
    env.insert(QStringLiteral("PYTHONIOENCODING"), QStringLiteral("utf-8"));
    env.insert(QStringLiteral("PYTHONDONTWRITEBYTECODE"), QStringLiteral("1"));
    if (!data.isEmpty()) env.insert(QStringLiteral("PSP_NATIVE_DATA_DIR"), data);
    process->setProcessEnvironment(env);
    process->setWorkingDirectory(root_);
    process->setProcessChannelMode(QProcess::MergedChannels);
    connect(process, &QProcess::readyReadStandardOutput, this, &Launcher::on_job_output);
    connect(process, &QProcess::finished, this, &Launcher::on_job_finished);
    connect(process, &QProcess::errorOccurred, this, [this, process](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart && process == process_) {
            job_last_error_ = QStringLiteral("Python could not be started");
            on_job_finished(-1, QProcess::CrashExit);
        }
    });

    job_entry_ = id;
    job_title_ = title;
    job_mode_ = mode;
    job_state_ = QStringLiteral("running");
    job_stage_ = stage;
    job_message_.clear();
    job_last_error_.clear();
    job_progress_ = -1;
    job_fps_ = -1;
    job_started_ = now_ms();
    job_finished_ = 0;
    job_stopping_ = job_aot_miss_ = job_session_started_ = job_disc_started_ = false;
    job_buffer_.clear();
    job_visible_ = true;
    log_.clear();
    QStringList shown = arguments;
    for (auto& argument : shown) argument = QDir::toNativeSeparators(argument);
    log_.append(QStringLiteral("$ python ") + shown.join(QLatin1Char(' ')));
    if (toolchain_.environmentSource != QLatin1String("inherited"))
        log_.append(QStringLiteral("# developer environment: ") + toolchain_.environmentSource);

    process->start(toolchain_.python.first(), toolchain_.python.mid(1) + arguments);
    emit jobChanged();
    changed();
}

void Launcher::on_job_output() {
    if (!process_) return;
    job_buffer_ += process_->readAllStandardOutput();
    bool updated = false;
    static const QRegularExpression ninja(QStringLiteral(R"(^\[(\d+)/(\d+)\])"));
    static const QRegularExpression fps(QStringLiteral(R"(^Perf: .* fps=([0-9.]+))"));
    qsizetype newline;
    while ((newline = job_buffer_.indexOf('\n')) >= 0) {
        QString line = QString::fromUtf8(job_buffer_.left(newline));
        job_buffer_.remove(0, newline + 1);
        line.remove(QLatin1Char('\r'));
        if (line.isEmpty()) continue;
        log_.append(line);
        if (line.contains(QLatin1String("AOT_MISS"))) job_aot_miss_ = true;
        const QString lower = line.toLower();
        if (lower.contains(QLatin1String("error")) || lower.startsWith(QLatin1String("blocked:")) ||
            line.startsWith(brand().value(QStringLiteral("name")).toString() + QLatin1Char(':')))
            if (!line.contains(QLatin1String("session started"))) job_last_error_ = line;
        // Inserting a disc is not a play. Count the first actual LoadExec in this session.
        if (!job_disc_started_ && job_entry_.startsWith(kXmbPrefix) && line.startsWith(QLatin1String("Booting game entry "))) {
            if (const Entry* game = model_.find(job_entry_.mid(kXmbPrefix.size()))) {
                Entry copy = *game;
                copy.lastPlayed = now_ms();
                ++copy.playCount;
                job_disc_started_ = true;
                model_.upsert(copy);
                schedule_save();
                changed();
            }
        }
        const QString stage = console::stage(line, job_mode_);
        if (!stage.isEmpty() && stage != job_stage_) {
            job_stage_ = stage;
            job_progress_ = -1;
            if (stage == QLatin1String("Running")) job_session_started_ = true;
            updated = true;
        }
        if (const auto match = fps.match(line); match.hasMatch()) {
            job_fps_ = match.captured(1).toDouble();
            job_session_started_ = updated = true;
            if (job_stage_ != QLatin1String("Running")) job_stage_ = QStringLiteral("Running");
            continue;
        }
        if (const auto match = ninja.match(line); match.hasMatch()) {
            const double total = match.captured(2).toDouble();
            if (total > 0) job_progress_ = match.captured(1).toDouble() / total;
            updated = true;
        }
    }
    if (updated) emit jobChanged();
}

void Launcher::on_job_finished(int code, QProcess::ExitStatus status) {
    if (!process_) return;
    on_job_output();
    kill_timer_.stop();
    process_->deleteLater();
    process_ = nullptr;
    job_finished_ = now_ms();
    QString result;
    if (job_stopping_) {
        job_state_ = QStringLiteral("stopped");
        job_message_ = job_mode_ == QLatin1String("play")    ? QStringLiteral("The session was closed")
                       : job_mode_ == QLatin1String("tools") ? QStringLiteral("The installation was cancelled")
                                                             : QStringLiteral("Preparation was cancelled");
        result = QStringLiteral("stopped");
    } else if (job_aot_miss_ || (job_mode_ == QLatin1String("play") && code == 3)) {
        job_state_ = QStringLiteral("aot-miss");
        job_message_ = QStringLiteral("The session stopped at code that was not prepared yet. Prepare again to include "
                                      "the captured code, then start a new session.");
        result = QStringLiteral("aot-miss");
    } else if (status == QProcess::NormalExit && code == 0) {
        job_state_ = QStringLiteral("succeeded");
        job_message_ = job_mode_ == QLatin1String("play")    ? QStringLiteral("The session ended normally")
                       : job_mode_ == QLatin1String("tools") ? QStringLiteral("The tools are ready")
                                                             : QStringLiteral("Native machine prepared");
        job_stage_ = job_mode_ == QLatin1String("play") ? QStringLiteral("Session ended") : QStringLiteral("Prepared");
        job_progress_ = 1;
        result = QStringLiteral("ok");
    } else {
        job_state_ = QStringLiteral("failed");
        job_message_ = job_last_error_.isEmpty() ? QStringLiteral("Exited with code %1").arg(code) : job_last_error_;
        result = QStringLiteral("failed");
    }
    log_.append(QStringLiteral("# exit code %1").arg(code));
    const bool discJob = job_entry_.startsWith(kXmbPrefix) && job_entry_ != kXmbPrefix;
    // A console job may also have installed the system software from the update package.
    if (job_entry_.startsWith(kXmbPrefix)) refresh_disc_routes();
    if (const Entry* e = model_.find(discJob ? job_entry_.mid(kXmbPrefix.size()) : job_entry_)) {
        Entry copy = *e;
        copy.lastResult = result;
        // A session starts only after preparation has completed.
        if (result == QLatin1String("ok") || job_session_started_ || result == QLatin1String("aot-miss")) copy.preparedAt = job_finished_;
        model_.upsert(copy);
        schedule_save();
    }
    const QString level = result == QLatin1String("ok") ? QStringLiteral("success")
                        : result == QLatin1String("failed") ? QStringLiteral("error") : QStringLiteral("warning");
    emit notify(level, job_title_, job_message_, {});
    emit jobChanged();
    changed();
    if (job_mode_ == QLatin1String("tools")) checkToolchain();
}

void Launcher::stopJob() {
    if (!process_ || job_stopping_) return;
    job_stopping_ = true;
    job_stage_ = QStringLiteral("Stopping…");
    emit jobChanged();
    kill_tree(false);
    kill_timer_.start();
}

// Windows: taskkill without /F asks each window of the tree to close, so the
// native machine writes its save and diagnostics; /F follows after a grace period.
void Launcher::kill_tree(bool force) {
    if (!process_) return;
    const qint64 pid = process_->processId();
    if (pid <= 0) return;
#ifdef Q_OS_WIN
    QStringList arguments{QStringLiteral("/PID"), QString::number(pid), QStringLiteral("/T")};
    if (force) arguments << QStringLiteral("/F");
    QProcess killer;
    configure_child(killer);
    killer.start(QStringLiteral("taskkill"), arguments);
    killer.waitForFinished(5000);
    if (force && process_) process_->kill();
#else
    ::kill(-static_cast<pid_t>(pid), force ? SIGKILL : SIGTERM);
#endif
}

void Launcher::dismissJob() {
    if (process_) return;
    job_visible_ = false;
    emit jobChanged();
}

// ---------------------------------------------------------------- settings

QString Launcher::language() const { return settings_.value(QStringLiteral("language")).toString(QStringLiteral("auto")); }
void Launcher::setLanguage(const QString& v) {
    if (v == language()) return;
    settings_.insert(QStringLiteral("language"), v);
    save_settings();
    emit settingsChanged();
}
QVariantList Launcher::keyBindings() const { return console::key_bindings(settings_); }
QVariantList Launcher::models() const { return console::models(); }
QVariantMap Launcher::sessionSettings() const { return console::session_settings(settings_); }
bool Launcher::setSessionSetting(const QString& key, const QVariant& value) {
    if (!console::session_setting_valid(key, value)) return false;
    auto session = settings_.value(QStringLiteral("session")).toObject();
    session.insert(key, QJsonValue::fromVariant(value));
    settings_.insert(QStringLiteral("session"), session);
    if (key == QLatin1String("optimization") || key == QLatin1String("model")) refresh_disc_routes();
    save_settings();
    emit settingsChanged();
    changed();
    return true;
}
void Launcher::resetSessionSettings() {
    settings_.remove(QStringLiteral("session"));
    refresh_disc_routes();
    save_settings();
    emit settingsChanged();
    changed();
}
bool Launcher::bindKey(const QString& button, int qtKey) {
    const int vk = console::qt_key_to_vk(qtKey);
    bool known = false;
    for (const auto& b : keyBindings()) known |= b.toMap().value(QStringLiteral("button")).toString() == button;
    if (!vk || !known) return false;
    auto controls = settings_.value(QStringLiteral("controls")).toObject();
    auto keys = controls.value(QStringLiteral("keys")).toObject();
    keys.insert(button, vk);
    controls.insert(QStringLiteral("keys"), keys);
    settings_.insert(QStringLiteral("controls"), controls);
    save_settings();
    emit settingsChanged();
    return true;
}
void Launcher::resetKeys() {
    auto controls = settings_.value(QStringLiteral("controls")).toObject();
    controls.remove(QStringLiteral("keys"));
    settings_.insert(QStringLiteral("controls"), controls);
    save_settings();
    emit settingsChanged();
}
QString Launcher::libraryView() const { return settings_.value(QStringLiteral("libraryView")).toString(QStringLiteral("grid")); }
void Launcher::setLibraryView(const QString& v) {
    if (v == libraryView()) return;
    settings_.insert(QStringLiteral("libraryView"), v);
    save_settings();
    emit settingsChanged();
}
QString Launcher::librarySort() const { return settings_.value(QStringLiteral("librarySort")).toString(QStringLiteral("title")); }
void Launcher::setLibrarySort(const QString& v) {
    if (v == librarySort()) return;
    settings_.insert(QStringLiteral("librarySort"), v);
    save_settings();
    emit settingsChanged();
}
bool Launcher::reduceMotion() const { return settings_.value(QStringLiteral("reduceMotion")).toBool(false); }
void Launcher::setReduceMotion(bool v) {
    settings_.insert(QStringLiteral("reduceMotion"), v);
    save_settings();
    emit settingsChanged();
}
bool Launcher::scanOnStart() const { return settings_.value(QStringLiteral("scanOnStart")).toBool(true); }
void Launcher::setScanOnStart(bool v) {
    settings_.insert(QStringLiteral("scanOnStart"), v);
    save_settings();
    emit settingsChanged();
}
QString Launcher::pythonPath() const { return settings_.value(QStringLiteral("pythonPath")).toString(); }
QString Launcher::devEnvironment() const { return settings_.value(QStringLiteral("devEnvironment")).toString(QStringLiteral("auto")); }
void Launcher::setDevEnvironment(const QString& v) {
    if (v == devEnvironment()) return;
    settings_.insert(QStringLiteral("devEnvironment"), v);
    save_settings();
    emit settingsChanged();
    checkToolchain();
}
// scripts/psp.py configures <data>/build (Ninja, Release) on first preparation.
QString Launcher::buildDir() const { return QDir::toNativeSeparators(QDir(cli_data_).filePath(QStringLiteral("build"))); }
QStringList Launcher::folders() const {
    QStringList list;
    for (const auto& value : settings_.value(QStringLiteral("folders")).toArray()) list << QDir::toNativeSeparators(value.toString());
    return list;
}

// ---------------------------------------------------------------- helpers

void Launcher::openFolder(const QString& path) const {
    // The README's content folders are created on request, inside the content root only.
    if (!QFileInfo::exists(path) && QDir::cleanPath(QDir::fromNativeSeparators(path)).startsWith(QDir::cleanPath(content_root()) + QLatin1Char('/')))
        QDir().mkpath(path);
    const QFileInfo info(path);
#ifdef Q_OS_WIN
    if (info.isFile()) {
        QProcess::startDetached(QStringLiteral("explorer.exe"), {QStringLiteral("/select,"), QDir::toNativeSeparators(info.absoluteFilePath())});
        return;
    }
#endif
    QDesktopServices::openUrl(QUrl::fromLocalFile(info.isFile() ? info.absolutePath() : info.absoluteFilePath()));
}
void Launcher::openUrl(const QString& url) const { QDesktopServices::openUrl(QUrl(url)); }
void Launcher::openProjectFile(const QString& relative) const {
    QDesktopServices::openUrl(QUrl::fromLocalFile(QDir(root_).filePath(relative)));
}
void Launcher::copyText(const QString& text) const { QGuiApplication::clipboard()->setText(text); }

// ---------------------------------------------------------------- package and updates

bool is_package(const QString& root) { return QFileInfo::exists(QDir(root).filePath(QStringLiteral("package-manifest.json"))); }

QString cli_data_dir(const QString& root) {
    const QString chosen = qEnvironmentVariable("PSP_NATIVE_DATA_DIR");
    if (!chosen.isEmpty()) return QDir(chosen).absolutePath();
    if (is_package(root))
        return QDir(QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation)).filePath(QStringLiteral("psp-native"));
    return QDir(root).filePath(QStringLiteral(".local"));
}

QString Launcher::updateChannel() const { return settings_.value(QStringLiteral("updateChannel")).toString(QStringLiteral("auto")); }
void Launcher::setUpdateChannel(const QString& v) {
    if (v == updateChannel() || !QStringList{QStringLiteral("auto"), QStringLiteral("stable"), QStringLiteral("beta"), QStringLiteral("alpha"), QStringLiteral("preview")}.contains(v)) return;
    settings_.insert(QStringLiteral("updateChannel"), v);
    save_settings();
    emit settingsChanged();
}

void Launcher::checkUpdates() {
    if (update_) return;
    if (!toolchain_.pythonReady()) {
        update_info_ = {{QStringLiteral("error"), toolchain_.problem}};
        emit updateChanged();
        return;
    }
    auto* process = new QProcess(this);
    update_ = process;
    configure_child(*process);
    process->setProcessEnvironment(toolchain_.environment);
    process->setWorkingDirectory(root_);
    connect(process, &QProcess::finished, this, [this, process] {
        process->deleteLater();
        const auto json = QJsonDocument::fromJson(process->readAllStandardOutput().trimmed().split('\n').last()).object();
        update_info_ = json.isEmpty() ? QVariantMap{{QStringLiteral("error"), QStringLiteral("The update check did not answer")}} : json.toVariantMap();
        update_info_.insert(QStringLiteral("checkedAt"), static_cast<double>(now_ms()));
        update_ = nullptr;
        emit updateChanged();
    });
    process->start(toolchain_.python.first(), toolchain_.python.mid(1) + QStringList{QDir(root_).filePath(QStringLiteral("scripts/update.py")),
                                                                                       QStringLiteral("--channel"), updateChannel()});
    emit updateChanged();
}

QString Launcher::formatSize(double bytes) const {
    const QLocale locale = language() == QLatin1String("pt-BR") ? QLocale(QLocale::Portuguese, QLocale::Brazil) : QLocale();
    return locale.formattedDataSize(static_cast<qint64>(bytes), 1, QLocale::DataSizeTraditionalFormat);
}
QString Launcher::formatDate(double ms) const {
    if (ms <= 0) return {};
    const QLocale locale = language() == QLatin1String("pt-BR") ? QLocale(QLocale::Portuguese, QLocale::Brazil)
                         : language() == QLatin1String("en") ? QLocale(QLocale::English, QLocale::UnitedStates) : QLocale();
    return locale.toString(QDateTime::fromMSecsSinceEpoch(static_cast<qint64>(ms)), QLocale::ShortFormat);
}
QString Launcher::formatDuration(double ms) const {
    const qint64 seconds = static_cast<qint64>(ms / 1000);
    return seconds >= 3600 ? QStringLiteral("%1:%2:%3").arg(seconds / 3600).arg(seconds / 60 % 60, 2, 10, QLatin1Char('0')).arg(seconds % 60, 2, 10, QLatin1Char('0'))
                           : QStringLiteral("%1:%2").arg(seconds / 60).arg(seconds % 60, 2, 10, QLatin1Char('0'));
}
} // namespace nl
