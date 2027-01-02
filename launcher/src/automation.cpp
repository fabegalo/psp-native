#include "automation.hpp"

#include "console.hpp"
#include "entry_model.hpp"
#include "launcher.hpp"

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QQmlApplicationEngine>
#include <QQuickWindow>
#include <QRegularExpression>
#include <QTextStream>
#include <QTemporaryDir>
#include <QTimer>
#include <QUrl>

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <memory>

namespace nl {
namespace {
std::atomic<int> qml_warnings{0};

void automation_message(QtMsgType type, const QMessageLogContext& context, const QString& message) {
    const char* name = "debug";
    switch (type) {
    case QtInfoMsg: name = "info"; break;
    case QtWarningMsg: name = "warning"; break;
    case QtCriticalMsg: name = "critical"; break;
    case QtFatalMsg: name = "fatal"; break;
    default: break;
    }
    const bool from_qml = message.contains(QLatin1String("qrc:/")) || message.contains(QLatin1String(".qml")) ||
                          (context.file != nullptr && QByteArray(context.file).endsWith(".qml"));
    if (type != QtDebugMsg && type != QtInfoMsg && from_qml) ++qml_warnings;
    std::fprintf(stderr, "qt %s: %s\n", name, message.toUtf8().constData());
    std::fflush(stderr);
    if (type == QtFatalMsg) std::abort();
}
QTextStream& out() {
    static QTextStream stream(stdout);
    return stream;
}
QQuickWindow* window_of(QQmlApplicationEngine& engine) {
    const auto roots = engine.rootObjects();
    return roots.isEmpty() ? nullptr : qobject_cast<QQuickWindow*>(roots.first());
}
} // namespace

void install_automation_message_handler() { qInstallMessageHandler(automation_message); }

Automation::Automation(Launcher& launcher, QQmlApplicationEngine& engine, AutomationOptions options, QObject* parent)
    : QObject(parent), launcher_(launcher), engine_(engine), options_(std::move(options)) {
    pages_ = {QStringLiteral("home"), QStringLiteral("library"), QStringLiteral("library-detail"), QStringLiteral("library-list"),
              QStringLiteral("firmware"), QStringLiteral("saves"), QStringLiteral("models"), QStringLiteral("controls"),
              QStringLiteral("video-audio"), QStringLiteral("diagnostics"), QStringLiteral("settings"), QStringLiteral("about")};
}

void Automation::start() {
    out() << "automation: data directory " << QDir::toNativeSeparators(launcher_.dataDir()) << Qt::endl;
    wait_idle([this] {
        const int entries = launcher_.gameCount() + launcher_.firmware()->count();
        out() << "automation: loaded " << entries << " entries (" << launcher_.gameCount() << " games)" << Qt::endl;
        const QString word = QCoreApplication::translate("Main", "Library");
        if ((launcher_.language() == QLatin1String("pt-BR") && word == QLatin1String("Library")) ||
            (launcher_.language() == QLatin1String("en") && word != QLatin1String("Library")))
            fail(QStringLiteral("the saved language was not applied"));
        if (!launcher_.toolchain().value(QStringLiteral("pythonReady")).toBool())
            fail(QStringLiteral("Python was not found: ") + launcher_.toolchain().value(QStringLiteral("problem")).toString());
        if (!options_.imports.isEmpty()) launcher_.importPaths(options_.imports);
        wait_idle([this] {
            if (!options_.imports.isEmpty()) check_saves();
            const auto previous = launcher_.insertedDisc();
            int accepted = 0, rejected = 0;
            for (int i = 0; i < launcher_.games()->count(); ++i) {
                const auto id = launcher_.games()->idAt(i);
                const auto status = launcher_.entry(id).value(QStringLiteral("status")).toString();
                if (status != QLatin1String("umd") && status != QLatin1String("media")) continue;
                const auto before = launcher_.insertedDisc();
                if (status == QLatin1String("umd")) {
                    if (!launcher_.insertDisc(id) || launcher_.insertedDisc() != id || !launcher_.insertDisc({}))
                        fail(QStringLiteral("UMD: verified disc not inserted or ejected"));
                    ++accepted;
                } else {
                    if (launcher_.insertDisc(id) || launcher_.insertedDisc() != before ||
                        launcher_.actions(id).value(QStringLiteral("canPlay")).toBool())
                        fail(QStringLiteral("UMD: unprepared disc changed drive or allowed play"));
                    ++rejected;
                }
            }
            if (!previous.isEmpty() && !launcher_.insertDisc(previous)) fail(QStringLiteral("UMD: drive restore"));
            out() << "automation: UMD prepared " << accepted << ", blocked " << rejected << Qt::endl;
            step();
        });
    });
}

// Memory Stick save export, import and backup, key bindings and session settings, in the CLI
// data folder of the test run. An existing save of the test name is never touched.
void Automation::check_saves() {
    const QString name = QStringLiteral("NLTEST00000SAVE");
    const QDir root(launcher_.saveRoot()), work(QDir(launcher_.dataDir()).filePath(QStringLiteral("save-check")));
    if (root.exists(name)) return fail(QStringLiteral("save check: refusing to touch an existing save in ") + root.path());
    const auto put = [](const QString& path, const QByteArray& data) {
        QFile f(path);
        return QDir().mkpath(QFileInfo(path).path()) && f.open(QIODevice::WriteOnly) && f.write(data) == data.size();
    };
    const auto get = [](const QString& path) {
        QFile f(path);
        return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
    };
    // Minimal PARAM.SFO with one UTF-8 string, TITLE: header, one index entry, key table at 36, data at 44.
    const auto sfo = [](const QByteArray& title) {
        QByteArray data;
        const auto u32 = [&](quint32 v) { for (int i = 0; i < 4; ++i) data.append(char(v >> (8 * i))); };
        data.append("\0PSF", 4); u32(0x101); u32(36); u32(44); u32(1);
        data.append("\0\0\x04\x02", 4); u32(title.size() + 1); u32(64); u32(0);
        data.append("TITLE\0\0\0", 8);
        return data + title + QByteArray(64 - title.size(), '\0');
    };
    const QString incoming = work.filePath(name), exported = work.filePath(QStringLiteral("exported"));
    if (!put(QDir(incoming).filePath(QStringLiteral("PARAM.SFO")), sfo("First")) || !put(QDir(incoming).filePath(QStringLiteral("DATA.BIN")), "A") ||
        !put(work.filePath(QStringLiteral("NOTASAVE/DATA.BIN")), "C"))
        return fail(QStringLiteral("save check: cannot write test files"));
    if (launcher_.importSave(QUrl::fromLocalFile(work.filePath(QStringLiteral("NOTASAVE")))) || root.exists(QStringLiteral("NOTASAVE")))
        fail(QStringLiteral("save check: a folder without PARAM.SFO was imported"));
    if (!launcher_.importSave(QUrl::fromLocalFile(incoming)) || get(root.filePath(name + QStringLiteral("/DATA.BIN"))) != "A")
        fail(QStringLiteral("save check: import"));
    bool listed = false;
    for (const auto& save : launcher_.saves())
        listed |= save.toMap().value(QStringLiteral("name")) == name && save.toMap().value(QStringLiteral("title")) == QStringLiteral("First");
    if (!listed) fail(QStringLiteral("save check: imported save not listed with its PARAM.SFO title"));
    put(QDir(incoming).filePath(QStringLiteral("DATA.BIN")), "B");
    if (!launcher_.importSave(QUrl::fromLocalFile(incoming)) || get(root.filePath(name + QStringLiteral("/DATA.BIN"))) != "B")
        fail(QStringLiteral("save check: replacing import"));
    const QDir backups(root.filePath(QStringLiteral("../../../save-backups")));
    const auto kept = backups.entryList({name + QStringLiteral(".*")}, QDir::Dirs);
    if (kept.size() != 1 || get(backups.filePath(kept.value(0) + QStringLiteral("/DATA.BIN"))) != "A")
        fail(QStringLiteral("save check: no backup of the previous save"));
    if (!launcher_.exportSave(name, QUrl::fromLocalFile(exported)) || get(QDir(exported).filePath(name + QStringLiteral("/DATA.BIN"))) != "B" ||
        launcher_.exportSave(name, QUrl::fromLocalFile(exported)))
        fail(QStringLiteral("save check: export (or an export overwrote a folder)"));
    QDir(root.filePath(name)).removeRecursively();
    for (const auto& b : kept) QDir(backups.filePath(b)).removeRecursively();
    QDir(work).removeRecursively();

    if (!launcher_.bindKey(QStringLiteral("Start"), Qt::Key_K) || launcher_.bindKey(QStringLiteral("Start"), Qt::Key_F8))
        fail(QStringLiteral("controls: binding"));
    bool bound = false;
    for (const auto& b : launcher_.keyBindings())
        bound |= b.toMap().value(QStringLiteral("button")) == QStringLiteral("Start") && b.toMap().value(QStringLiteral("vk")).toInt() == 'K';
    if (!bound) fail(QStringLiteral("controls: settings"));
    launcher_.resetKeys();
    for (const auto& b : launcher_.keyBindings())
        if (b.toMap().value(QStringLiteral("button")) == QStringLiteral("Start") && b.toMap().value(QStringLiteral("vk")).toInt() != 0x0d)
            fail(QStringLiteral("controls: reset"));
    if (!launcher_.setSessionSetting(QStringLiteral("ge"), QStringLiteral("sync")) || launcher_.setSessionSetting(QStringLiteral("model"), QStringLiteral("psp-0000")) ||
        launcher_.setSessionSetting(QStringLiteral("lanes"), QStringLiteral("9")) || launcher_.sessionSettings().value(QStringLiteral("ge")) != QStringLiteral("sync"))
        fail(QStringLiteral("session settings: validation"));
    launcher_.resetSessionSettings();
    if (launcher_.sessionSettings().value(QStringLiteral("ge")) != QStringLiteral("thread")) fail(QStringLiteral("session settings: reset"));
    // No commercial content or compiler is needed to check the CLI boundary.
    QTemporaryDir fixture(QDir(launcher_.dataDir()).filePath(QStringLiteral("xmb-test-XXXXXX")));
    if (!fixture.isValid()) return fail(QStringLiteral("XMB: temporary directory"));
    const QDir data(fixture.path());
    Entry update;
    update.kind = QStringLiteral("firmware");
    update.role = QStringLiteral("system-update");
    update.headerTitle = QStringLiteral("6.61");
    update.status = QStringLiteral("ready");
    update.path = data.filePath(QStringLiteral("EBOOT.PBP"));
    update.sha256 = QString(64, QLatin1Char('b'));
    const auto install = [&](const QString& profile) {
        const QString folder = data.filePath(profile + QStringLiteral("/firmware/%1/F0").arg(update.sha256));
        return put(data.filePath(profile + QStringLiteral("/build/prx-abi.txt")), "test") &&
               QDir().mkpath(folder + QStringLiteral("/../F1")) &&
               put(folder + QStringLiteral("/kd/registry.prx"), "test") && put(folder + QStringLiteral("/vsh/module/vshmain.prx"), "test") &&
               put(folder + QStringLiteral("/vsh/etc/version.txt"), "release:6.61:");
    };
    const QString disc_model = QStringLiteral("psp-1000"), go = QStringLiteral("psp-go");
    if (!install(QStringLiteral("first")) || console::installed_flash(fixture.path(), {update}, disc_model).isEmpty() ||
        !console::installed_flash(fixture.path(), {update}, go).isEmpty() ||
        !install(QStringLiteral("second")) || !console::installed_flash(fixture.path(), {update}, disc_model).isEmpty())
        fail(QStringLiteral("XMB: installed flash discovery or ambiguity"));
    // The update file alone is a system source; an unsupported package or a vanished file is not.
    Entry other = update;
    other.status = QStringLiteral("unsupported");
    Entry go_update = update;
    go_update.role = QStringLiteral("system-update-go");
    go_update.path = data.filePath(QStringLiteral("GO.PBP"));
    if (!console::system_update({update}, {}, disc_model).isEmpty() || !put(update.path, "pbp") || !put(go_update.path, "pbp") ||
        console::system_update({other, go_update, update}, {}, disc_model) != update.path ||
        console::system_update({update, go_update}, {}, go) != go_update.path || !console::system_update({update}, {}, go).isEmpty() ||
        !console::system_update({other}, {}, disc_model).isEmpty())
        fail(QStringLiteral("XMB: system update selection"));
    const auto fresh = console::command(nullptr, QStringLiteral("play"), true, {{QStringLiteral("xmbUpdate"), update.path}},
                                        fixture.path(), fixture.path());
    if (!fresh.error.isEmpty() || fresh.arguments.value(2) != update.path)
        fail(QStringLiteral("XMB: first start from the update file"));
    const QString flash = data.filePath(QStringLiteral("test flash0"));
    Entry disc;
    disc.system = QStringLiteral("psp");
    disc.path = data.filePath(QStringLiteral("test game.iso"));
    disc.sha256 = QString(64, QLatin1Char('a'));
    disc.status = QStringLiteral("unsupported");
    disc.reasonCode = QStringLiteral("encrypted-executable");
    QJsonObject settings{{QStringLiteral("xmbFlash"), flash},
                         {QStringLiteral("controls"), QJsonObject{{QStringLiteral("keys"), QJsonObject{{QStringLiteral("Home"), 72}}}}},
                         {QStringLiteral("session"), QJsonObject{{QStringLiteral("volume"), 0}, {QStringLiteral("lanes"), 4}}}};
    const auto request = [&](const Entry* e, const char* mode, bool xmb = true) {
        return console::command(e, QString::fromLatin1(mode), xmb, settings, fixture.path(), fixture.path());
    };
    if (request(nullptr, "play").error.isEmpty()) fail(QStringLiteral("XMB: accepted missing flash"));
    if (!put(flash + QStringLiteral("/kd/registry.prx"), "prx") || !put(flash + QStringLiteral("/vsh/module/vshmain.prx"), "prx") ||
        !put(disc.path, "iso")) return fail(QStringLiteral("XMB: fixture"));
    if (request(nullptr, "play").error.isEmpty() || !data.mkpath(QStringLiteral("F1")))
        fail(QStringLiteral("XMB: accepted flash0 without its flash1"));
    const auto empty = request(nullptr, "play");
    const auto refused = [&] { return !request(&disc, "play").error.isEmpty(); };
    if (!empty.error.isEmpty() || empty.arguments.contains(QStringLiteral("--umd")) ||
        !refused() || !request(&disc, "prepare").arguments.contains(QStringLiteral("--umd")))
        fail(QStringLiteral("XMB: first preparation must not require an existing catalog"));
    const QString catalog = data.filePath(QStringLiteral("catalog/%1.json").arg(disc.sha256));
    const auto record = [&](const QString& file) {
        return QJsonDocument(QJsonObject{{QStringLiteral("sha256"), disc.sha256},
                                         {QStringLiteral("module"), QJsonObject{{QStringLiteral("path"), file}}}}).toJson();
    };
    if (!put(catalog, "{}") || !refused() ||
        !put(catalog, record(QStringLiteral("PSP_GAME/SYSDIR/BOOT.BIN"))) || !refused())
        return fail(QStringLiteral("XMB: catalog filter"));
    // The PSP Go starts neither a disc nor the other models' system software.
    const auto session = settings.value(QStringLiteral("session"));
    settings.insert(QStringLiteral("session"), QJsonObject{{QStringLiteral("model"), go}});
    settings.insert(QStringLiteral("xmbUpdate"), go_update.path);
    if (request(&disc, "prepare").error.isEmpty() || request(nullptr, "play").arguments.value(2) != go_update.path)
        fail(QStringLiteral("XMB: PSP Go without a drive"));
    settings.insert(QStringLiteral("session"), session);
    settings.remove(QStringLiteral("xmbUpdate"));
    disc.status = QStringLiteral("ready");
    if (!request(&disc, "prepare").arguments.contains(QStringLiteral("--umd")) || !refused() ||
        request(&disc, "prepare", false).error.isEmpty() || request(&disc, "play", false).error.isEmpty())
        fail(QStringLiteral("XMB: a direct-only import must be preparable through the menu only"));
    disc.status = QStringLiteral("unsupported");
    if (!put(catalog, record(QStringLiteral("PSP_GAME/SYSDIR/EBOOT.BIN"))) || !refused() ||
        console::prepared_umd(disc, fixture.path(), fixture.path(), QStringLiteral("auto")))
        return fail(QStringLiteral("XMB: catalog alone cannot authorize insertion"));
    disc.viaXmb = true; // Exercise command construction after the preparation gate.
    if (disc.libraryStatus() != QLatin1String("umd") || disc.ready() ||
        console::session_setting_valid(QStringLiteral("xmbSeconds"), QStringLiteral("oops")))
        fail(QStringLiteral("XMB: library route or invalid timeout"));
    const auto prep = request(&disc, "prepare").arguments;
    const auto play = request(&disc, "play").arguments;
    if (prep.value(1) != QStringLiteral("prepare-prx") || prep.value(2) != flash || !prep.contains(QStringLiteral("--vsh-set")) ||
        !prep.contains(disc.path) || !prep.join(' ').contains(QStringLiteral("--model psp-1000")) || prep.contains(QStringLiteral("--start-vsh")) || prep.contains(QStringLiteral("--console-state")) ||
        play.value(1) != QStringLiteral("check-prx") || !play.contains(QStringLiteral("--start-vsh")) ||
        !play.contains(QStringLiteral("--console-state")) || !play.contains(QStringLiteral("--vsh-set")) ||
        !play.join(' ').contains(QStringLiteral("--umd ") + disc.path) || !play.join(' ').contains(QStringLiteral("--seconds 0")) ||
        !play.join(' ').contains(QStringLiteral("--volume 0")) || !play.join(' ').contains(QStringLiteral("--lanes 4")) ||
        !play.join(' ').contains(QStringLiteral("Home=72")) || request(&disc, "play", false).error.isEmpty())
        fail(QStringLiteral("XMB: offline preparation, controls or direct-boot gate"));
    Entry homebrew = disc;
    homebrew.viaXmb = false;
    homebrew.system = QStringLiteral("homebrew");
    homebrew.path = data.filePath(QStringLiteral("test.elf"));
    homebrew.status = QStringLiteral("ready");
    const auto direct = request(&homebrew, "play", false).arguments;
    if (direct.value(1) != QStringLiteral("play") || direct.value(2) != homebrew.path || direct.contains(QStringLiteral("--vsh-set")))
        fail(QStringLiteral("XMB: homebrew command changed"));
    out() << "automation: original XMB and direct boot commands ok" << Qt::endl;
    out() << "automation: saves, controls and session settings ok" << Qt::endl;
}

void Automation::wait_idle(const std::function<void()>& next, int timeout_ms) {
    auto clock = std::make_shared<QElapsedTimer>();
    clock->start();
    auto timer = new QTimer(this);
    timer->setInterval(50);
    auto idle_ticks = std::make_shared<int>(0);
    connect(timer, &QTimer::timeout, this, [this, timer, clock, idle_ticks, next, timeout_ms] {
        if (launcher_.loaded() && launcher_.pendingTasks() == 0 && !launcher_.jobRunning()) ++*idle_ticks;
        else *idle_ticks = 0;
        if (*idle_ticks >= 3) {
            timer->stop();
            timer->deleteLater();
            next();
        } else if (clock->elapsed() > timeout_ms) {
            timer->stop();
            timer->deleteLater();
            fail(QStringLiteral("timed out waiting for background work"));
            finish();
        }
    });
    timer->start();
}

void Automation::step() {
    auto* window = window_of(engine_);
    if (window == nullptr) {
        fail(QStringLiteral("no window"));
        return finish();
    }
    if (pages_.isEmpty()) return run_job();
    const QString page = pages_.takeFirst();
    if (page == QLatin1String("library-detail") && !launcher_.gameCount()) return step();
    QVariant ok;
    if (!QMetaObject::invokeMethod(window, "automationShow", Q_RETURN_ARG(QVariant, ok), Q_ARG(QVariant, page)) || !ok.toBool())
        fail(QStringLiteral("page '%1' could not be shown").arg(page));
    QTimer::singleShot(options_.screenshot_dir.isEmpty() ? 150 : 900, this, [this, page] {
        auto* current = window_of(engine_);
        const QString shown = current ? current->property("currentPageName").toString() : QString();
        if (!page.startsWith(shown)) fail(QStringLiteral("expected page '%1', window shows '%2'").arg(page, shown));
        else out() << "automation: page " << page << " ok" << Qt::endl;
        capture(page);
        step();
    });
}

void Automation::run_job() {
    if (options_.job_id.isEmpty()) return finish();
    const bool tools = options_.job_mode == QLatin1String("tools");
    if (tools && !tools_shown_) {
        // The question a user confirms, over the home page.
        tools_shown_ = true;
        auto* home = window_of(engine_);
        QVariant shown;
        if (home) QMetaObject::invokeMethod(home, "automationShow", Q_RETURN_ARG(QVariant, shown), Q_ARG(QVariant, QStringLiteral("tools")));
        QTimer::singleShot(900, this, [this] {
            capture(QStringLiteral("tools"));
            run_job();
        });
        return;
    }
    const QString id = options_.job_id;
    options_.job_id.clear();
    if (launcher_.actions(id).value(QStringLiteral("target")).toString().startsWith(QLatin1String("xmb:"))) {
        out() << "automation: XMB discs " << launcher_.xmb().value(QStringLiteral("discs")).toList().size()
              << ", build tools " << launcher_.toolchain().value(QStringLiteral("buildReady")).toBool() << Qt::endl;
    }
    bool started = tools && launcher_.installTools();
    const auto status = launcher_.entry(id).value(QStringLiteral("status")).toString();
    if (tools) {
    } else if (options_.job_mode == QLatin1String("play") && (status == QLatin1String("umd") || status == QLatin1String("media"))) {
        auto* home = window_of(engine_);
        QVariant result;
        started = home && launcher_.insertDisc(id) && launcher_.insertedDisc() == id &&
                  QMetaObject::invokeMethod(home, "automationStartConsole", Q_RETURN_ARG(QVariant, result)) && result.toBool();
    } else {
        started = options_.job_mode == QLatin1String("play") ? launcher_.play(id) : launcher_.prepare(id);
    }
    if (!started) {
        fail(QStringLiteral("job refused: ") + launcher_.actions(id).value(QStringLiteral("reason")).toString());
        return finish();
    }
    out() << "automation: job started " << id << Qt::endl;
    auto* window = window_of(engine_);
    QVariant ok;
    if (window) QMetaObject::invokeMethod(window, "automationShow", Q_RETURN_ARG(QVariant, ok), Q_ARG(QVariant, QStringLiteral("job")));
    QTimer::singleShot(4000, this, [this] { capture(QStringLiteral("job-running")); });
    wait_idle([this, tools] {
        if (tools && !launcher_.toolchain().value(QStringLiteral("buildReady")).toBool()) fail(QStringLiteral("the tools are not ready"));
        if (tools || launcher_.jobState() == QLatin1String("failed")) out() << launcher_.jobLog()->text().right(3000) << Qt::endl;
        if (launcher_.jobEntryId().startsWith(QLatin1String("xmb:"))) {
            const QString log = launcher_.jobLog()->text();
            out() << "automation: XMB reused " << log.count(QLatin1String("Reusing identical PRX build inputs:")) << " PRX inputs" << Qt::endl;
            for (const QString& line : log.split(QLatin1Char('\n')))
                if (line.startsWith(QLatin1String("Booting game entry ")) || line.startsWith(QLatin1String("Stage: ")) ||
                    line.startsWith(QLatin1String("Running original VSH")) || line.startsWith(QLatin1String("Display nonzero frames=")) ||
                    line.startsWith(QLatin1String("UMD inserted:")) || line.startsWith(QLatin1String("Blocked:")))
                    out() << line << Qt::endl;
        }
        out() << "automation: job " << launcher_.jobState() << ": " << launcher_.jobMessage() << Qt::endl;
        capture(QStringLiteral("job-finished"));
        if (launcher_.jobState() == QLatin1String("failed")) fail(QStringLiteral("job failed"));
        finish();
    }, 3600000);
}

void Automation::capture(const QString& name) {
    if (options_.screenshot_dir.isEmpty()) return;
    auto* window = window_of(engine_);
    if (window == nullptr) return;
    QDir().mkpath(options_.screenshot_dir);
    const QString file = QDir(options_.screenshot_dir).filePath(name + QStringLiteral(".png"));
    const QImage image = window->grabWindow();
    if (image.isNull() || !image.save(file)) fail(QStringLiteral("could not capture %1").arg(file));
    else out() << "automation: captured " << QDir::toNativeSeparators(file) << " (" << image.width() << "x" << image.height() << ")" << Qt::endl;
}

void Automation::fail(const QString& message) {
    ++failures_;
    out() << "automation: FAIL " << message << Qt::endl;
}

void Automation::finish() {
    const QString previous = launcher_.language();
    launcher_.setLanguage(QStringLiteral("pt-BR"));
    if (QCoreApplication::translate("Main", "Library") != QString::fromUtf8("Biblioteca"))
        fail(QStringLiteral("Portuguese translation unavailable"));
    launcher_.setLanguage(QStringLiteral("en"));
    if (QCoreApplication::translate("Main", "Library") != QStringLiteral("Library"))
        fail(QStringLiteral("English translation unavailable"));
    launcher_.setLanguage(previous);
    if (!QRegularExpression(QStringLiteral(R"(^\d+\.\d+\.\d+(-(preview|alpha|beta|rc|ci)\.\d+|-dev)?$)")).match(launcher_.version()).hasMatch())
        fail(QStringLiteral("version missing: ") + launcher_.version());

    launcher_.flush();
    // The library read back from disk is what the next start restores.
    QFile file(QDir(launcher_.dataDir()).filePath(QStringLiteral("library.json")));
    if (!file.open(QIODevice::ReadOnly)) {
        // Opening an empty, never-edited library need not create a file.
        if (options_.expect_entries != 0 || options_.expect_ready > 0 || file.exists() ||
            launcher_.gameCount() || launcher_.firmware()->count())
            fail(QStringLiteral("library.json was not written"));
    } else {
        const auto entries = QJsonDocument::fromJson(file.readAll()).object().value(QStringLiteral("entries")).toArray();
        // A persisted probe describes the source. Only the active profile knows
        // which UMDs have verified artifacts for the XMB.
        const int ready = launcher_.readyCount();
        out() << "automation: persisted " << entries.size() << " entries (" << ready << " ready in profile)" << Qt::endl;
        if (options_.expect_entries >= 0 && entries.size() != options_.expect_entries)
            fail(QStringLiteral("expected %1 persisted entries").arg(options_.expect_entries));
        if (options_.expect_ready >= 0 && ready != options_.expect_ready)
            fail(QStringLiteral("expected %1 ready entries").arg(options_.expect_ready));
    }
    if (const int warnings = qml_warnings.load(); warnings > 0) fail(QStringLiteral("%1 QML warning(s) reported").arg(warnings));
    out() << (failures_ == 0 ? "automation: passed" : "automation: failed") << Qt::endl;
    QCoreApplication::exit(failures_ == 0 ? 0 : 1);
}
} // namespace nl
