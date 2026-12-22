#include "toolchain.hpp"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QSysInfo>
#include <QVariantList>

#ifdef Q_OS_WIN
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <unistd.h>
#endif

namespace nl {
void configure_child(QProcess& process) {
#ifdef Q_OS_WIN
    process.setCreateProcessArgumentsModifier(
        [](QProcess::CreateProcessArguments* args) { args->flags |= CREATE_NO_WINDOW; });
#else
    process.setChildProcessModifier([] { ::setpgid(0, 0); });
#endif
}

namespace {
struct Output {
    bool ok{};
    QString text;
};

Output run(const QString& program, const QStringList& arguments, const QProcessEnvironment& env, int timeout_ms = 15000) {
    QProcess process;
    configure_child(process);
    process.setProcessEnvironment(env);
    process.setProcessChannelMode(QProcess::MergedChannels);
    process.start(program, arguments);
    if (!process.waitForStarted(5000)) return {};
    if (!process.waitForFinished(timeout_ms)) {
        process.kill();
        process.waitForFinished(2000);
        return {};
    }
    return {process.exitStatus() == QProcess::NormalExit && process.exitCode() == 0,
            QString::fromLocal8Bit(process.readAll())};
}

QString first_line(const QString& text) {
    for (const auto& line : text.split(QLatin1Char('\n')))
        if (!line.trimmed().isEmpty()) return line.trimmed();
    return {};
}

QString find(const QString& name, const QProcessEnvironment& env) {
    const QStringList dirs = env.value(QStringLiteral("PATH")).split(QDir::listSeparator(), Qt::SkipEmptyParts);
    return QStandardPaths::findExecutable(name, dirs);
}

#ifdef Q_OS_WIN
// Environment after VsDevCmd.bat, or empty when no Visual Studio C++ install is found.
QProcessEnvironment developer_environment(QString* source) {
    const auto system = QProcessEnvironment::systemEnvironment();
    const QString vswhere = QDir(system.value(QStringLiteral("ProgramFiles(x86)"))).filePath(
        QStringLiteral("Microsoft Visual Studio/Installer/vswhere.exe"));
    if (!QFileInfo::exists(vswhere)) return {};
    const QString arch = QSysInfo::currentCpuArchitecture() == QLatin1String("arm64") ? QStringLiteral("arm64")
                                                                                       : QStringLiteral("amd64");
    const auto where = run(vswhere, {QStringLiteral("-latest"), QStringLiteral("-products"), QStringLiteral("*"),
                                     QStringLiteral("-requires"), arch == QLatin1String("arm64")
                                         ? QStringLiteral("Microsoft.VisualStudio.Component.VC.Tools.ARM64")
                                         : QStringLiteral("Microsoft.VisualStudio.Component.VC.Tools.x86.x64"),
                                     QStringLiteral("-property"), QStringLiteral("installationPath"), QStringLiteral("-utf8")},
                           system);
    const QString install = first_line(where.text);
    const QString script = QDir(install).filePath(QStringLiteral("Common7/Tools/VsDevCmd.bat"));
    if (!where.ok || install.isEmpty() || !QFileInfo::exists(script)) return {};
    QProcess process;
    configure_child(process);
    process.setProcessEnvironment(system);
    process.setProgram(system.value(QStringLiteral("ComSpec"), QStringLiteral("cmd.exe")));
    process.setNativeArguments(QStringLiteral("/d /s /c \"\"%1\" -no_logo -arch=%2 -host_arch=%2 >nul 2>&1 && set\"")
                                   .arg(QDir::toNativeSeparators(script), arch));
    process.start();
    if (!process.waitForFinished(60000) || process.exitCode() != 0) return {};
    QProcessEnvironment env;
    for (const auto& line : QString::fromLocal8Bit(process.readAllStandardOutput()).split(QStringLiteral("\r\n"))) {
        const auto split = line.indexOf(QLatin1Char('='));
        if (split > 0) env.insert(line.left(split), line.mid(split + 1));
    }
    if (env.isEmpty()) return {};
    // VsDevCmd does not put Visual Studio's own Clang ("C++ Clang tools") on PATH;
    // add it as Visual Studio's CMake integration does.
    const QString llvm = QDir(env.value(QStringLiteral("VCINSTALLDIR"))).filePath(
        arch == QLatin1String("arm64") ? QStringLiteral("Tools/Llvm/ARM64/bin") : QStringLiteral("Tools/Llvm/x64/bin"));
    if (QFileInfo::exists(QDir(llvm).filePath(QStringLiteral("clang-cl.exe"))))
        env.insert(QStringLiteral("PATH"), QDir::toNativeSeparators(llvm) + QLatin1Char(';') + env.value(QStringLiteral("PATH")));
    *source = QDir::toNativeSeparators(script);
    return env;
}
#endif

#ifdef Q_OS_LINUX
// bin/ of the pinned private compiler that "psp.py tools" installs, or empty before that.
QString private_compiler(const QString& root) {
    QFile lock(QDir(root).filePath(QStringLiteral("release-tools.lock.json")));
    if (!lock.open(QIODevice::ReadOnly)) return {};
    const QString host = QSysInfo::currentCpuArchitecture() == QLatin1String("arm64") ? QStringLiteral("linux-arm64") : QStringLiteral("linux-x64");
    const QString folder = QJsonDocument::fromJson(lock.readAll()).object().value(host).toObject()
                               .value(QStringLiteral("toolset")).toObject().value(QStringLiteral("folder")).toString();
    const QDir tools(QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation) + QStringLiteral("/psp-native/tools/") + folder);
    return !folder.isEmpty() && tools.exists(QStringLiteral("toolset.json")) ? tools.filePath(QStringLiteral("bin")) : QString();
}
#endif

#ifdef Q_OS_MACOS
// Without Apple's Command Line Tools, /usr/bin/clang++ exists but only opens the installation dialog.
bool apple_tools(const QProcessEnvironment& env) {
    const auto selected = run(QStringLiteral("/usr/bin/xcode-select"), {QStringLiteral("-p")}, env);
    const QDir folder(first_line(selected.text));
    return selected.ok && (folder.exists(QStringLiteral("usr/bin/clang++")) ||
                           folder.exists(QStringLiteral("Toolchains/XcodeDefault.xctoolchain/usr/bin/clang++")));
}
#endif
} // namespace

bool Toolchain::buildReady() const {
    if (!pythonReady()) return false;
    for (const auto& tool : tools)
        if (!tool.found) return false;
    return true;
}

QVariantMap Toolchain::toMap() const {
    QVariantList list;
    list.push_back(QVariantMap{{QStringLiteral("name"), QStringLiteral("Python")},
                               {QStringLiteral("found"), pythonReady()},
                               {QStringLiteral("path"), python.join(QLatin1Char(' '))},
                               {QStringLiteral("version"), pythonVersion}});
    for (const auto& tool : tools)
        list.push_back(QVariantMap{{QStringLiteral("name"), tool.name}, {QStringLiteral("found"), tool.found},
                                   {QStringLiteral("path"), QDir::toNativeSeparators(tool.path)},
                                   {QStringLiteral("version"), tool.version}});
    return {{QStringLiteral("checked"), checked},
            {QStringLiteral("pythonReady"), pythonReady()},
            {QStringLiteral("buildReady"), buildReady()},
            {QStringLiteral("environment"), environmentSource},
            {QStringLiteral("problem"), problem},
            {QStringLiteral("tools"), list}};
}

Toolchain detect_toolchain(const QString& python_override, const QString& dev_environment, const QStringList& build_tools,
                           const QString& root) {
    Toolchain result;
    result.checked = true;
    result.environment = QProcessEnvironment::systemEnvironment();
    result.environmentSource = QStringLiteral("inherited");
#ifdef Q_OS_WIN
    bool missing = false;
    for (const auto& tool : build_tools) missing = missing || find(tool, result.environment).isEmpty();
    // clang-cl also needs the Windows SDK and C++ library paths of a developer shell.
    missing = missing || !result.environment.contains(QStringLiteral("INCLUDE"));
    if (missing && dev_environment != QLatin1String("inherit")) {
        QString source;
        auto env = developer_environment(&source);
        if (!env.isEmpty()) {
            result.environment = env;
            result.environmentSource = source;
        }
    }
#else
    Q_UNUSED(dev_environment)
#ifdef Q_OS_MACOS
    // An app opened from Finder does not get the shell's PATH, where Homebrew installs CMake and Ninja.
    result.environment.insert(QStringLiteral("PATH"), result.environment.value(QStringLiteral("PATH")) +
                                                          QStringLiteral(":/opt/homebrew/bin:/usr/local/bin"));
#endif
#endif
    // A release package carries pinned Python, CMake and Ninja; they come first.
    QStringList path = result.environment.value(QStringLiteral("PATH")).split(QDir::listSeparator(), Qt::SkipEmptyParts);
#ifdef Q_OS_WIN
    // Development launchers built with Ninja can reuse the tools recorded beside
    // this executable. Never search user content or change the system PATH.
    QFile cache(QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("CMakeCache.txt")));
    if (dev_environment != QLatin1String("inherit") && !QFileInfo::exists(QDir(root).filePath(QStringLiteral("package-manifest.json"))) &&
        cache.open(QIODevice::ReadOnly | QIODevice::Text)) {
        while (!cache.atEnd()) {
            const QByteArray line = cache.readLine().trimmed();
            const QString name = line.startsWith("CMAKE_COMMAND:INTERNAL=") ? QStringLiteral("cmake")
                               : line.startsWith("CMAKE_MAKE_PROGRAM:FILEPATH=") ? QStringLiteral("ninja") : QString();
            if (name.isEmpty() || !find(name, result.environment).isEmpty()) continue;
            const QFileInfo tool(QString::fromUtf8(line.mid(line.indexOf('=') + 1)));
            if (tool.isAbsolute() && tool.isFile() && tool.fileName().toLower() == name + QStringLiteral(".exe"))
                path.append(QDir::toNativeSeparators(tool.absolutePath()));
        }
    }
#endif
    for (const auto& relative : {QStringLiteral("tools"), QStringLiteral("tools/cmake/bin")}) {
        const QString dir = QDir(root).filePath(relative);
        if (QFileInfo(dir).isDir()) path.prepend(QDir::toNativeSeparators(dir));
    }
#ifdef Q_OS_LINUX
    // A package prepares only with its private compiler; a source checkout prefers this system's.
    const bool packaged = QFileInfo::exists(QDir(root).filePath(QStringLiteral("package-manifest.json")));
    const QString compiler = packaged || find(QStringLiteral("clang++"), result.environment).isEmpty() ? private_compiler(root) : QString();
    if (!compiler.isEmpty()) path.prepend(compiler);
    // The bundled Python looks for certificates where Debian keeps them; other distributions differ.
    for (const auto& bundle : {QStringLiteral("/etc/ssl/certs/ca-certificates.crt"), QStringLiteral("/etc/pki/tls/certs/ca-bundle.crt"),
                               QStringLiteral("/etc/ssl/ca-bundle.pem"), QStringLiteral("/etc/ssl/cert.pem")}) {
        if (result.environment.contains(QStringLiteral("SSL_CERT_FILE")) || !QFileInfo::exists(bundle)) continue;
        result.environment.insert(QStringLiteral("SSL_CERT_FILE"), bundle);
    }
#endif
    result.environment.insert(QStringLiteral("PATH"), path.join(QDir::listSeparator()));
    // Python: an explicit choice, else the usual launchers. The version check also
    // rejects the Windows Store alias, which exists on PATH but is not Python.
    QList<QStringList> candidates;
#ifdef Q_OS_WIN
    const QString bundled = QDir(root).filePath(QStringLiteral("tools/python/python.exe"));
#else
    const QString bundled = QDir(root).filePath(QStringLiteral("tools/python/bin/python3"));
#endif
    if (!python_override.isEmpty()) candidates.push_back({python_override});
    else if (QFileInfo::exists(bundled)) candidates.push_back({bundled});
    else {
#ifdef Q_OS_WIN
        candidates = {{QStringLiteral("py"), QStringLiteral("-3")}, {QStringLiteral("python")}, {QStringLiteral("python3")}};
#else
        candidates = {{QStringLiteral("python3")}, {QStringLiteral("python")}};
#endif
    }
    static const QRegularExpression version(QStringLiteral(R"(Python (\d+)\.(\d+)(\.\d+)?)"));
    for (const auto& candidate : candidates) {
        const QString program = QFileInfo(candidate.first()).isAbsolute() ? candidate.first()
                                                                          : find(candidate.first(), result.environment);
        if (program.isEmpty()) continue;
        const auto out = run(program, candidate.mid(1) + QStringList{QStringLiteral("--version")}, result.environment);
        const auto match = version.match(out.text);
        if (!out.ok || !match.hasMatch()) continue;
        if (match.captured(1).toInt() < 3 || (match.captured(1).toInt() == 3 && match.captured(2).toInt() < 10)) {
            result.problem = QStringLiteral("Python 3.10 or newer is required");
            continue;
        }
        result.python = QStringList{program} + candidate.mid(1);
        result.pythonVersion = match.captured(0);
        result.problem.clear();
        break;
    }
    if (result.python.isEmpty() && result.problem.isEmpty()) result.problem = QStringLiteral("Python 3.10+ was not found");

    for (const auto& name : build_tools) {
        ToolReport report;
        report.name = name;
        report.path = find(name, result.environment);
#ifdef Q_OS_LINUX
        if (packaged && name == QLatin1String("clang++") && compiler.isEmpty()) report.path.clear();
#endif
#ifdef Q_OS_MACOS
        if (name == QLatin1String("clang++") && !apple_tools(result.environment)) report.path.clear();
#endif
        report.found = !report.path.isEmpty();
        if (report.found) report.version = first_line(run(report.path, {QStringLiteral("--version")}, result.environment).text);
        else if (result.problem.isEmpty())
            result.problem = QStringLiteral("The preparation tools are not installed yet");
        result.tools.push_back(report);
    }
    return result;
}
} // namespace nl
