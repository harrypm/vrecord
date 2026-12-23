#include "Platform.h"
#include "UvcCapture.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QHash>
#include <QProcess>
#include <QSaveFile>
#include <QScreen>
#include <QStandardPaths>

#ifdef Q_OS_WIN
#include <windows.h>
#include <tlhelp32.h>
#else
#include <cerrno>
#include <csignal>
#include <sys/types.h>
#include <unistd.h>
#endif
#ifdef Q_OS_LINUX
#include <sys/prctl.h>
#endif
#ifdef Q_OS_MACOS
#include <libproc.h>
#endif

namespace Platform {

namespace {

#ifndef Q_OS_WIN
struct ProcessEntry {
    qint64 pid = 0;
    qint64 parent = 0;
    QString command;
};

// every process with its parent and full command line (ps works the same on
// macOS and Linux with these options)
QVector<ProcessEntry> processTable() {
    QVector<ProcessEntry> table;
    QProcess ps;
    ps.start(QStringLiteral("ps"), {QStringLiteral("-A"), QStringLiteral("-o"), QStringLiteral("pid=,ppid=,command=")});
    if (!ps.waitForFinished(5000)) {
        ps.kill();
        return table;
    }
    const QStringList lines = QString::fromLocal8Bit(ps.readAllStandardOutput()).split(QLatin1Char('\n'), Qt::SkipEmptyParts);
    for (const QString& raw : lines) {
        const QString line = raw.trimmed();
        const qsizetype first = line.indexOf(QLatin1Char(' '));
        if (first < 0) {
            continue;
        }
        const QString rest = line.mid(first).trimmed();
        const qsizetype second = rest.indexOf(QLatin1Char(' '));
        ProcessEntry entry;
        entry.pid = line.left(first).toLongLong();
        entry.parent = (second < 0 ? rest : rest.left(second)).toLongLong();
        entry.command = second < 0 ? QString() : rest.mid(second).trimmed();
        if (entry.pid > 0) {
            table << entry;
        }
    }
    return table;
}

// pid and every descendant, parents before children
QVector<ProcessEntry> processTree(qint64 root) {
    const QVector<ProcessEntry> table = processTable();
    QMultiHash<qint64, int> children;
    int rootIndex = -1;
    for (int i = 0; i < table.size(); ++i) {
        children.insert(table[i].parent, i);
        if (table[i].pid == root) {
            rootIndex = i;
        }
    }
    QVector<ProcessEntry> tree;
    if (rootIndex >= 0) {
        tree << table[rootIndex];
    } else {
        ProcessEntry entry;
        entry.pid = root;
        tree << entry;
    }
    for (int i = 0; i < tree.size(); ++i) {
        for (int child : children.values(tree[i].pid)) {
            tree << table[child];
        }
    }
    return tree;
}

QString executableName(const QString& command) {
    const QString first = command.section(QLatin1Char(' '), 0, 0);
    return QFileInfo(first).fileName();
}
#endif

QStringList appendUnique(QStringList list, const QString& dir) {
    const QString clean = QDir::cleanPath(dir);
    if (!list.contains(clean) && QFileInfo(clean).isDir()) {
        list << clean;
    }
    return list;
}

}  // namespace

QString exe(const QString& baseName) {
#ifdef Q_OS_WIN
    if (baseName.endsWith(QStringLiteral(".exe"), Qt::CaseInsensitive) || baseName.endsWith(QStringLiteral(".com"), Qt::CaseInsensitive)) {
        return baseName;
    }
    return baseName + QStringLiteral(".exe");
#else
    return baseName;
#endif
}

QStringList toolDirs(const QString& packageRoot) {
    QStringList dirs;
    dirs = appendUnique(dirs, QDir(packageRoot).filePath(QStringLiteral("bin")));
    dirs = appendUnique(dirs, packageRoot);
#ifndef Q_OS_WIN
    // the .pkg / .deb layout keeps the tools beside the script's prefix
    dirs = appendUnique(dirs, QDir(packageRoot).filePath(QStringLiteral("lib/vrecord/bin")));
    dirs = appendUnique(dirs, QDir(packageRoot).filePath(QStringLiteral("../lib/vrecord/bin")));
    // the macOS .app: the script in Contents/MacOS, the tools in Contents/Resources/bin
    dirs = appendUnique(dirs, QDir(packageRoot).filePath(QStringLiteral("../Resources/bin")));
#endif
    return dirs;
}

namespace {
// a system-wide vrecord .pkg install's tools: a fallback AFTER the PATH, so an
// older install (an ffmpeg-ma without avfoundation) never wins over the tools
// a run puts on its PATH (CI's freshly built ones, a developer's own)
QString systemToolDir() {
#ifdef Q_OS_WIN
    return {};
#else
    const QString dir = QStringLiteral("/usr/local/lib/vrecord/bin");
    return QFileInfo(dir).isDir() ? dir : QString();
#endif
}
}  // namespace

QString resourcesDir(const QString& packageRoot) {
    for (const QString& candidate : {QDir(packageRoot).filePath(QStringLiteral("Resources")),
                                     QDir(packageRoot).filePath(QStringLiteral("../share/vrecord/Resources")),
                                     QDir(packageRoot).filePath(QStringLiteral("share/vrecord/Resources"))}) {
        if (QFileInfo(QDir(candidate).filePath(QStringLiteral("vrecord_functions"))).isFile()) {
            return QDir::cleanPath(candidate);
        }
    }
    return {};
}

QString findTool(const QString& packageRoot, const QStringList& baseNames) {
    const QStringList dirs = toolDirs(packageRoot);
    for (const QString& base : baseNames) {
        // the platform's executable name first (tool.exe on Windows), then
        // the bare name: bundled scripts have no extension (bin/dvpackager
        // is a bash script - found as "Not packaged" when only .exe was tried)
        QStringList names{exe(base)};
        if (names.first() != base) {
            names << base;
        }
        for (const QString& name : names) {
            for (const QString& dir : dirs) {
                const QString candidate = QDir(dir).filePath(name);
                const QFileInfo info(candidate);
                if (info.exists() && info.isFile()) {
                    return candidate;
                }
            }
        }
    }
    QStringList fallback;
#ifndef Q_OS_WIN
    // a GUI app started from the Finder / a desktop file has a minimal PATH
    fallback << QStringLiteral("/opt/homebrew/bin") << QStringLiteral("/usr/local/bin")
             << QStringLiteral("/home/linuxbrew/.linuxbrew/bin") << QStringLiteral("/usr/bin");
#endif
    const QString systemDir = systemToolDir();
    for (const QString& base : baseNames) {
        QString found = QStandardPaths::findExecutable(exe(base));
        if (found.isEmpty() && !systemDir.isEmpty()) {
            found = QStandardPaths::findExecutable(exe(base), {systemDir});
        }
        if (found.isEmpty() && !fallback.isEmpty()) {
            found = QStandardPaths::findExecutable(exe(base), fallback);
        }
        if (!found.isEmpty()) {
            return found;
        }
    }
    return {};
}

QString findTool(const QString& packageRoot, const QString& baseName) {
    return findTool(packageRoot, QStringList{baseName});
}

QString toolPath(const QString& packageRoot, const QString& baseName) {
    const QString found = findTool(packageRoot, baseName);
    return found.isEmpty() ? QDir(packageRoot).filePath(QStringLiteral("bin/") + exe(baseName)) : found;
}

QString besideProgram(const QString& baseName) {
    if (!QCoreApplication::instance()) {
        return {};
    }
    const QString appDir = QCoreApplication::applicationDirPath();
    QStringList dirs{appDir};
    if (appDir.endsWith(QStringLiteral(".app/Contents/MacOS"))) {
        dirs << QDir(appDir).filePath(QStringLiteral("../../.."));
    }
    for (const QString& dir : dirs) {
        const QFileInfo candidate(QDir(dir).filePath(exe(baseName)));
        if (candidate.isFile() && candidate.isExecutable()) {
            return QDir::cleanPath(candidate.absoluteFilePath());
        }
    }
    return {};
}

QString childPath(const QString& packageRoot, const QString& currentPath) {
    QStringList parts;
    for (const QString& dir : toolDirs(packageRoot)) {
        parts << QDir::toNativeSeparators(dir);
    }
    if (!currentPath.isEmpty()) {
        parts << currentPath;
    }
#ifdef Q_OS_WIN
    return parts.join(QLatin1Char(';'));
#else
    // a system-wide vrecord .pkg install: after the PATH (see systemToolDir)
    const QString systemDir = systemToolDir();
    if (!systemDir.isEmpty() && !currentPath.split(QLatin1Char(':')).contains(systemDir)) {
        parts << systemDir;
    }
    // Finder / desktop launches: keep the package managers' tools reachable
    for (const QString& dir : {QStringLiteral("/opt/homebrew/bin"), QStringLiteral("/usr/local/bin"),
                               QStringLiteral("/home/linuxbrew/.linuxbrew/bin"), QStringLiteral("/usr/bin"), QStringLiteral("/bin")}) {
        if (!currentPath.split(QLatin1Char(':')).contains(dir) && QFileInfo(dir).isDir()) {
            parts << dir;
        }
    }
    return parts.join(QLatin1Char(':'));
#endif
}

QString findBash() {
#ifdef Q_OS_WIN
    const QString msysBash = QStringLiteral("C:/msys64/usr/bin/bash.exe");
    if (QFileInfo::exists(msysBash)) {
        return msysBash;
    }
    const QString gitBash = QStringLiteral("%1/Git/bin/bash.exe").arg(QDir::fromNativeSeparators(qEnvironmentVariable("ProgramFiles")));
    if (QFileInfo::exists(gitBash)) {
        return gitBash;
    }
    return {};
#else
    // the backend needs bash 4 or later; macOS ships 3.2 in /bin, so
    // Homebrew's comes first there
    for (const QString& candidate : {QStringLiteral("/opt/homebrew/bin/bash"), QStringLiteral("/usr/local/bin/bash"),
                                     QStringLiteral("/home/linuxbrew/.linuxbrew/bin/bash"), QStringLiteral("/bin/bash"),
                                     QStringLiteral("/usr/bin/bash")}) {
        if (QFileInfo(candidate).isExecutable()) {
            return candidate;
        }
    }
    return QStandardPaths::findExecutable(QStringLiteral("bash"));
#endif
}

QString posixToolsDir(const QString& bash) {
#ifdef Q_OS_WIN
    const QString dir = QFileInfo(bash).absolutePath();
    if (dir.endsWith(QStringLiteral("/Git/bin"), Qt::CaseInsensitive)) {
        return QDir(dir).filePath(QStringLiteral("../usr/bin"));
    }
    return dir;
#else
    return QFileInfo(bash).absolutePath();
#endif
}

QString toBashPath(const QString& path) {
#ifdef Q_OS_WIN
    QString value = path;
    value.replace(QLatin1Char('\\'), QLatin1Char('/'));
    if (value.size() >= 3 && value[1] == QLatin1Char(':') && value[2] == QLatin1Char('/')) {
        const QChar drive = value[0].toLower();
        return QStringLiteral("/%1/%2").arg(drive, value.mid(3));
    }
    return value;
#else
    return path;
#endif
}

QString bashMissingHint() {
#ifdef Q_OS_WIN
    return QStringLiteral("Install MSYS2 (msys2.org) to C:\\msys64, or Git for Windows.");
#elif defined(Q_OS_MACOS)
    return QStringLiteral("Install bash 4 or later: brew install bash");
#else
    return QStringLiteral("Install bash with your package manager.");
#endif
}

void prepareChild(QProcess* process) {
#ifdef Q_OS_WIN
    process->setCreateProcessArgumentsModifier([](QProcess::CreateProcessArguments* args) {
        args->flags |= CREATE_NO_WINDOW;
    });
#elif defined(Q_OS_LINUX)
    // like the Windows kill-on-close job: a child must not outlive the GUI
    // and keep holding the DeckLink
    process->setChildProcessModifier([] { ::prctl(PR_SET_PDEATHSIG, SIGTERM); });
#else
    Q_UNUSED(process);
#endif
}

bool pidAlive(qint64 pid) {
    if (pid <= 0) {
        return false;
    }
#ifdef Q_OS_WIN
    HANDLE handle = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, DWORD(pid));
    if (!handle) {
        return false;
    }
    DWORD code = 0;
    const bool alive = GetExitCodeProcess(handle, &code) && code == STILL_ACTIVE;
    CloseHandle(handle);
    return alive;
#else
    return ::kill(pid_t(pid), 0) == 0 || errno == EPERM;
#endif
}

void killTree(qint64 pid) {
    if (pid <= 0) {
        return;
    }
#ifdef Q_OS_WIN
    QProcess killer;
    killer.start(QStringLiteral("taskkill.exe"), {QStringLiteral("/PID"), QString::number(pid), QStringLiteral("/T"), QStringLiteral("/F")});
    killer.waitForFinished(5000);
#else
    const QVector<ProcessEntry> tree = processTree(pid);
    // children first, so nothing gets re-parented and missed
    for (auto it = tree.crbegin(); it != tree.crend(); ++it) {
        ::kill(pid_t(it->pid), SIGKILL);
    }
#endif
}

int closePlayerWindows(qint64 shellPid) {
#ifdef Q_OS_WIN
    Q_UNUSED(shellPid);
    // the shell names its player window "mode:record - ..." / "mode:passthrough
    // - ..." (WINDOW_NAME in _setup_vrecord_process); post WM_CLOSE to each
    int count = 0;
    EnumWindows([](HWND hwnd, LPARAM param) -> BOOL {
        wchar_t title[64] = {};
        if (IsWindowVisible(hwnd) && GetWindowTextW(hwnd, title, 64) > 0 && wcsncmp(title, L"mode:", 5) == 0) {
            PostMessageW(hwnd, WM_CLOSE, 0, 0);
            ++*reinterpret_cast<int*>(param);
        }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&count));
    return count;
#else
    // the player gets that title on its command line (ffplay -window_title,
    // mpv --title); SDL and mpv treat SIGTERM as closing the window, so the
    // capture is finalised as if the user had closed it
    int count = 0;
    for (const ProcessEntry& entry : processTree(shellPid)) {
        if (entry.pid != shellPid && entry.command.contains(QStringLiteral("mode:"))) {
            const QString name = executableName(entry.command);
            if (name.startsWith(QStringLiteral("ffplay")) || name.startsWith(QStringLiteral("mpv"))) {
                ::kill(pid_t(entry.pid), SIGTERM);
                ++count;
            }
        }
    }
    // no player window (VRECORD_HEADLESS: the command line, CI): the shell's
    // player is a cat draining the monitor pipe - ending it is the window
    // closing
    if (count == 0 && qEnvironmentVariable("VRECORD_HEADLESS") == QLatin1String("1")) {
        for (const ProcessEntry& entry : processTree(shellPid)) {
            if (entry.pid != shellPid && executableName(entry.command) == QLatin1String("cat")) {
                ::kill(pid_t(entry.pid), SIGTERM);
                ++count;
            }
        }
    }
    return count;
#endif
}

void sweepOrphanedTestStreams(bool background) {
#ifdef Q_OS_WIN
    // background (GUI): never block the window on PowerShell, and spare our
    // own children (a test signal started meanwhile is not an orphan)
    const QString command = QStringLiteral("Get-CimInstance Win32_Process -Filter \"Name='ffmpeg-ma.exe'\" | "
                                           "Where-Object { $_.CommandLine -match 'vrecord-test-signal' -and $_.ParentProcessId -ne %1 } | "
                                           "ForEach-Object { Stop-Process -Id $_.ProcessId -Force }")
                                .arg(QCoreApplication::applicationPid());
    const QStringList arguments{QStringLiteral("-NoProfile"), QStringLiteral("-WindowStyle"), QStringLiteral("Hidden"),
                                QStringLiteral("-Command"), command};
    if (background) {
        QProcess::startDetached(QStringLiteral("powershell.exe"), arguments);
        return;
    }
    QProcess sweeper;
    sweeper.start(QStringLiteral("powershell.exe"), arguments);
    sweeper.waitForFinished(5000);
#else
    Q_UNUSED(background);   // ps is quick enough to run inline
    const qint64 self = QCoreApplication::applicationPid();
    for (const ProcessEntry& entry : processTable()) {
        if (entry.parent != self && executableName(entry.command).startsWith(QStringLiteral("ffmpeg"))
            && entry.command.contains(QStringLiteral("vrecord-test-signal"))) {
            ::kill(pid_t(entry.pid), SIGKILL);
        }
    }
#endif
}

int countProcesses(const QString& baseName) {
#ifdef Q_OS_WIN
    // tasklist prints "INFO: No tasks are running..." when nothing matches
    const QString image = exe(baseName);
    QProcess tasklist;
    tasklist.start(QStringLiteral("tasklist.exe"), {QStringLiteral("/NH"), QStringLiteral("/FI"), QStringLiteral("IMAGENAME eq %1").arg(image)});
    tasklist.waitForFinished(5000);
    return QString::fromUtf8(tasklist.readAllStandardOutput()).count(image);
#else
    int count = 0;
    for (const ProcessEntry& entry : processTable()) {
        if (executableName(entry.command) == baseName) {
            ++count;
        }
    }
    return count;
#endif
}

QString stateDir(const QString& packageRoot) {
#ifdef Q_OS_WIN
    // the Windows packages are per-user folders: state lives beside the exe
    return packageRoot;
#else
    Q_UNUSED(packageRoot);
    // an .app bundle or a system prefix is not ours to write into
    QString dir = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
    if (dir.isEmpty()) {
        dir = QDir(QDir::tempPath()).filePath(QStringLiteral("vrecord-qt6"));
    }
    QDir().mkpath(dir);
    return dir;
#endif
}

int smallestScreenHeight() {
#ifdef Q_OS_WIN
    // ffplay (SDL) is DPI-unaware on Windows: logical pixels at the system DPI
    HDC screenDc = GetDC(nullptr);
    const int dpi = screenDc ? GetDeviceCaps(screenDc, LOGPIXELSY) : 96;
    if (screenDc) {
        ReleaseDC(nullptr, screenDc);
    }
    const double dpiScale = dpi > 0 ? dpi / 96.0 : 1.0;
    int smallest = 0;
    EnumDisplayMonitors(nullptr, nullptr, [](HMONITOR monitor, HDC, LPRECT, LPARAM data) -> BOOL {
        MONITORINFO info{};
        info.cbSize = sizeof(info);
        if (GetMonitorInfoW(monitor, &info)) {
            auto* value = reinterpret_cast<int*>(data);
            const int height = info.rcMonitor.bottom - info.rcMonitor.top;
            if (height > 0 && (*value == 0 || height < *value)) {
                *value = height;
            }
        }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&smallest));
    return smallest > 0 ? qRound(smallest / dpiScale) : 0;
#else
    if (!qobject_cast<QGuiApplication*>(QCoreApplication::instance())) {
        return 0;
    }
    int smallest = 0;
    for (const QScreen* screen : QGuiApplication::screens()) {
        const int height = screen->geometry().height();
        if (height > 0 && (smallest == 0 || height < smallest)) {
            smallest = height;
        }
    }
    return smallest;
#endif
}

QString gpuDecodeMethod() {
#if defined(Q_OS_WIN)
    // d3d11va: any DirectX 11 GPU (NVIDIA / AMD / Intel); measured ~3x less
    // CPU than software HEVC decoding. (d3d12va fails on some HEVC files and
    // is not used.)
    return QStringLiteral("d3d11va");
#elif defined(Q_OS_MACOS)
    return QStringLiteral("videotoolbox");
#else
    return QStringLiteral("auto");
#endif
}

QString gpuFrameFormat() {
#if defined(Q_OS_WIN)
    return QStringLiteral("d3d11");
#elif defined(Q_OS_MACOS)
    return QStringLiteral("videotoolbox_vld");
#else
    return QString();   // -hwaccel auto: the surface type is not known up front
#endif
}

}  // namespace Platform

// ---------------------------------------------------------------- Uvc::deviceHolder
// (declared in UvcCapture.h; here because it is OS code, and the test
// programs that link BackendController link this file, not the widgets)

#ifdef Q_OS_WIN
namespace {
// "ffmpeg-ma.exe (PID 52848)"; with when it started (FILETIME as an
// integer, 0 when unknown) for the parent check
QString processLabel(DWORD pid, quint64* created = nullptr) {
    QString name;
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (process) {
        wchar_t path[MAX_PATH];
        DWORD length = MAX_PATH;
        if (QueryFullProcessImageNameW(process, 0, path, &length)) {
            name = QFileInfo(QString::fromWCharArray(path, int(length))).fileName();
        }
        FILETIME start{}, end{}, kernel{}, user{};
        if (created && GetProcessTimes(process, &start, &end, &kernel, &user)) {
            *created = (quint64(start.dwHighDateTime) << 32) | start.dwLowDateTime;
        }
        CloseHandle(process);
    }
    return name.isEmpty() ? QStringLiteral("PID %1").arg(pid) : QStringLiteral("%1 (PID %2)").arg(name).arg(pid);
}

DWORD parentProcess(DWORD pid) {
    DWORD parent = 0;
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE) {
        return 0;
    }
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    for (BOOL more = Process32FirstW(snapshot, &entry); more; more = Process32NextW(snapshot, &entry)) {
        if (entry.th32ProcessID == pid) {
            parent = entry.th32ParentProcessID;
            break;
        }
    }
    CloseHandle(snapshot);
    return parent;
}
}  // namespace
#endif

#ifdef Q_OS_MACOS
namespace {
// "gvusb2-capture (PID 5123)"; its parent's PID when asked
QString processLabel(pid_t pid, pid_t* parent = nullptr) {
    char name[2 * MAXCOMLEN + 1] = {};
    proc_name(pid, name, sizeof(name));
    if (parent) {
        proc_bsdinfo info{};
        *parent = proc_pidinfo(pid, PROC_PIDTBSDINFO, 0, &info, sizeof(info)) == int(sizeof(info)) ? pid_t(info.pbi_ppid) : 0;
    }
    return name[0] ? QStringLiteral("%1 (PID %2)").arg(QString::fromLocal8Bit(name)).arg(pid) : QStringLiteral("PID %1").arg(pid);
}
}  // namespace
#endif

QString Uvc::deviceHolder(const QString& device) {
#ifdef Q_OS_MACOS
    // the GV-USB2 direct: the capturing gvusb2-capture's status file (its
    // PID), and what started it (this Vrecord, another one, a script)
    if (!isGvusb2Direct(device)) {
        return {};
    }
    const Gvusb2Status status = gvusb2LoadStatus();
    if (!status.fresh || !status.streaming || status.pid <= 0 || status.pid == ::getpid() || ::kill(pid_t(status.pid), 0) != 0) {
        return {};   // nothing captures (or it was killed before its last word)
    }
    pid_t parent = 0;
    QString holder = processLabel(pid_t(status.pid), &parent);
    if (parent == ::getpid()) {
        holder += QStringLiteral(", started by this Vrecord");
    } else if (parent > 1) {
        holder += QStringLiteral(", started by %1").arg(processLabel(parent));
    }
    return holder;
#elif defined(Q_OS_WIN)
    if (!device.trimmed().startsWith(QStringLiteral("GV-USB2"), Qt::CaseInsensitive)) {
        return {};
    }
    // the driver's SignalStatus (GV-USB2-Universal src/windows/dshow/
    // controls.h): HKCU\Software\GV-USB2-Universal\Status, value Signal
    struct {
        ULONGLONG tick;      // GetTickCount64 at the update
        DWORD pid;           // the process that wrote it
        DWORD streaming;     // 1 while that process captures video
        DWORD standard, present, locked, is50hz, raw;
    } status{};
    DWORD size = sizeof(status);
    if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\GV-USB2-Universal\\Status", L"Signal", RRF_RT_REG_BINARY, nullptr,
                     &status, &size) != ERROR_SUCCESS
        || size != sizeof(status)) {
        return {};
    }
    const ULONGLONG now = GetTickCount64();
    if (!status.streaming || status.tick > now || now - status.tick > 3000 || status.pid == GetCurrentProcessId()) {
        return {};
    }
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, status.pid);
    if (!process) {
        if (GetLastError() == ERROR_INVALID_PARAMETER) {
            return {};   // gone (killed: it never published its stop)
        }
    } else {
        const bool alive = WaitForSingleObject(process, 0) == WAIT_TIMEOUT;
        CloseHandle(process);
        if (!alive) {
            return {};
        }
    }
    // the capture runs in an ffmpeg (or another DirectShow program): name
    // what started it too, which is the window to stop it in. A parent that
    // started after it is a reused PID, not its parent
    quint64 created = 0;
    QString holder = processLabel(status.pid, &created);
    const DWORD parent = parentProcess(status.pid);
    if (parent == GetCurrentProcessId()) {
        holder += QStringLiteral(", started by this Vrecord");
    } else if (parent) {
        quint64 parentCreated = 0;
        const QString parentLabel = processLabel(parent, &parentCreated);
        if (created && parentCreated && parentCreated <= created && !parentLabel.startsWith(QStringLiteral("explorer.exe"), Qt::CaseInsensitive)) {
            holder += QStringLiteral(", started by %1").arg(parentLabel);
        }
    }
    return holder;
#else
    Q_UNUSED(device)
    return {};
#endif
}

// ---------------------------------------------------------------- GV-USB2 direct: shared files
// (declared in UvcCapture.h; the format: GV-USB2-Universal
// src/tools/shared-controls.h)

QString Uvc::gvusb2SharedDir() {
    const QString overridden = qEnvironmentVariable("GVUSB2_SHARED_DIR");
    if (!overridden.isEmpty()) {
        return overridden;
    }
#ifdef Q_OS_MACOS
    return QDir::homePath() + QStringLiteral("/Library/Application Support/GV-USB2-Universal");
#else
    const QString xdg = qEnvironmentVariable("XDG_CONFIG_HOME");
    return (xdg.isEmpty() ? QDir::homePath() + QStringLiteral("/.config") : xdg) + QStringLiteral("/gvusb2-universal");
#endif
}

namespace {
// key=value lines
QHash<QString, QString> readKeyValues(const QString& path) {
    QHash<QString, QString> values;
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly | QIODevice::Text)) {
        return values;
    }
    const QList<QByteArray> lines = file.readAll().split('\n');
    for (const QByteArray& line : lines) {
        const int eq = line.indexOf('=');
        if (eq > 0) {
            values.insert(QString::fromUtf8(line.left(eq)).trimmed(), QString::fromUtf8(line.mid(eq + 1)).trimmed());
        }
    }
    return values;
}
}  // namespace

Uvc::Gvusb2Controls Uvc::gvusb2LoadControls() {
    Gvusb2Controls controls;
    const QHash<QString, QString> values = readKeyValues(gvusb2SharedDir() + QStringLiteral("/controls"));
    controls.svideo = values.value(QStringLiteral("input")) == QStringLiteral("svideo");
    for (int i = 0; i < kGvusb2ControlCount; ++i) {
        bool ok = false;
        const int value = values.value(QString::fromLatin1(kGvusb2Controls[i].key)).toInt(&ok);
        if (ok) {
            controls.values[i] = qBound(0, value, kGvusb2Controls[i].maximum);
        }
    }
    return controls;
}

bool Uvc::gvusb2SaveControls(const Gvusb2Controls& controls, QString* errorMessage) {
    const QString dir = gvusb2SharedDir();
    QDir().mkpath(dir);
    // whole, renamed into place: the capture never reads half a file
    QSaveFile file(dir + QStringLiteral("/controls"));
    if (!file.open(QIODevice::WriteOnly | QIODevice::Text)) {
        if (errorMessage) {
            *errorMessage = file.errorString();
        }
        return false;
    }
    QByteArray text = "input=" + QByteArray(controls.svideo ? "svideo" : "composite") + '\n';
    for (int i = 0; i < kGvusb2ControlCount; ++i) {
        text += QByteArray(kGvusb2Controls[i].key) + '=' + QByteArray::number(qBound(0, controls.values[i], kGvusb2Controls[i].maximum)) + '\n';
    }
    file.write(text);
    if (!file.commit()) {
        if (errorMessage) {
            *errorMessage = file.errorString();
        }
        return false;
    }
    return true;
}

Uvc::Gvusb2Status Uvc::gvusb2LoadStatus() {
    Gvusb2Status status;
    const QHash<QString, QString> values = readKeyValues(gvusb2SharedDir() + QStringLiteral("/status"));
    if (!values.contains(QStringLiteral("time_ms"))) {
        return status;
    }
    status.read = true;
    const qint64 age = QDateTime::currentMSecsSinceEpoch() - values.value(QStringLiteral("time_ms")).toLongLong();
    status.fresh = age >= -1000 && age <= 3000;
    status.pid = values.value(QStringLiteral("pid")).toLongLong();
    status.streaming = values.value(QStringLiteral("streaming")) == QStringLiteral("1");
    status.pal = values.value(QStringLiteral("standard")) == QStringLiteral("pal");
    status.svideo = values.value(QStringLiteral("input")) == QStringLiteral("svideo");
    status.present = values.value(QStringLiteral("present")) == QStringLiteral("1");
    status.locked = values.value(QStringLiteral("locked")) == QStringLiteral("1");
    status.is50hz = values.value(QStringLiteral("is50hz")) == QStringLiteral("1");
    status.frames = values.value(QStringLiteral("frames")).toULongLong();
    status.missing = values.value(QStringLiteral("missing")).toULongLong();
    return status;
}
