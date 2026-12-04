#include "MainWindow.h"
#include "Platform.h"

#include <QApplication>
#include <QDateTime>
#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QIcon>
#include <QScreen>
#include <QTextStream>
#include <QTimer>

int main(int argc, char* argv[]) {
#ifdef Q_OS_LINUX
    // ffmpeg-ma's own alsa-lib reads the system's /etc/alsa/conf.d, whose
    // pulse/pipewire hooks load plugins from the system plugin folder; with
    // its built-in plugin path the hook fails, the config is dropped and NO
    // ALSA device opens ("Unknown PCM hw:CARD=..."). Point it (and every
    // tool started from here) at the system's plugins unless already set.
    if (qEnvironmentVariableIsEmpty("ALSA_PLUGIN_DIR")) {
        for (const char* dir : {"/usr/lib/x86_64-linux-gnu/alsa-lib", "/usr/lib/aarch64-linux-gnu/alsa-lib",
                                "/usr/lib64/alsa-lib", "/usr/lib/alsa-lib"}) {
            if (QFileInfo(QString::fromLatin1(dir)).isDir()) {
                qputenv("ALSA_PLUGIN_DIR", dir);
                break;
            }
        }
    }
#endif
    // --cli: the window runs offscreen unless --show asks for it
    bool cliRequested = false;
    bool cliShow = false;
    for (int i = 1; i < argc; ++i) {
        cliRequested = cliRequested || QByteArray(argv[i]) == QByteArray("--cli");
        cliShow = cliShow || QByteArray(argv[i]) == QByteArray("--show");
    }
    if (cliRequested && !cliShow && qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM")) {
        qputenv("QT_QPA_PLATFORM", "offscreen");
    }
    QApplication app(argc, argv);
    QApplication::setApplicationName(QStringLiteral("vrecord-qt6"));
    QApplication::setOrganizationName(QStringLiteral("vrecord"));
    // the name users see (window titles, dialogs); the application name
    // above stays: it keys stored settings
    QApplication::setApplicationDisplayName(QStringLiteral("Vrecord"));
    // the vrecord icon of the GTK launcher (also the exe icon via vrecord.rc)
    QApplication::setWindowIcon(QIcon(QStringLiteral(":/vrecord.ico")));

    const QString appDir = QCoreApplication::applicationDirPath();
    // the package root holds the vrecord shell backend (vrecord, Resources/)
    // and bin/ with the tools:
    //   Windows packages   the exe's folder (or its parent)
    //   macOS .app         Contents/Resources/backend
    //   Linux / prefix     <prefix>/share/vrecord (or the exe's parent)
    //   development        the repository the build folder sits in
    // VRECORD_PACKAGE_ROOT overrides it.
    const auto isPackageRoot = [](const QString& dir) {
        return QFileInfo(QDir(dir).filePath(QStringLiteral("vrecord"))).isFile()
               || QFileInfo::exists(QDir(dir).filePath(QStringLiteral("vrecord.cmd")));
    };
    QStringList candidates;
    if (qEnvironmentVariableIsSet("VRECORD_PACKAGE_ROOT")) {
        candidates << qEnvironmentVariable("VRECORD_PACKAGE_ROOT");
    }
    candidates << appDir << QDir(appDir).filePath(QStringLiteral(".."))
               << QDir(appDir).filePath(QStringLiteral("../Resources/backend"))
               << QDir(appDir).filePath(QStringLiteral("../share/vrecord"));
    for (QDir up(appDir); up.cdUp();) {
        candidates << up.absolutePath();
        if (up.isRoot()) {
            break;
        }
    }
    QString packageRoot = appDir;
    for (const QString& candidate : candidates) {
        if (isPackageRoot(candidate)) {
            packageRoot = QFileInfo(candidate).absoluteFilePath();
            break;
        }
    }

    const QString startupLogPath = QDir(Platform::stateDir(packageRoot)).filePath(QStringLiteral("VrecordQt6-startup.log"));
    QFile startupLog(startupLogPath);
    startupLog.open(QIODevice::WriteOnly | QIODevice::Text | QIODevice::Truncate);
    QTextStream log(&startupLog);
    const auto writeLog = [&log](const QString& message) {
        log << QDateTime::currentDateTime().toString(Qt::ISODate) << ' ' << message << '\n';
        log.flush();
    };
    writeLog(QStringLiteral("startup"));
    writeLog(QStringLiteral("appDir=%1").arg(QDir::toNativeSeparators(appDir)));
    writeLog(QStringLiteral("packageRoot=%1").arg(QDir::toNativeSeparators(packageRoot)));

    // VrecordQt6 --cli [options] COMMAND ... (MainWindowCli.cpp): the window,
    // driven by name - the same settings, actions and checks as the GUI
    if (cliRequested) {
        MainWindow::CliOptions options;
        QStringList command;
        QString configPath;
        bool monitor = false;
        bool started = false;
        for (int i = 1; i < argc; ++i) {
            const QString arg = QString::fromLocal8Bit(argv[i]);
            const bool hasValue = i + 1 < argc;
            if (started) {
                command << arg;
            } else if (arg == QLatin1String("--cli") || arg == QLatin1String("--show")) {
            } else if (arg == QLatin1String("--config") && hasValue) {
                configPath = QFileInfo(QString::fromLocal8Bit(argv[++i])).absoluteFilePath();
            } else if (arg == QLatin1String("--scratch")) {
                options.scratch = true;
            } else if (arg == QLatin1String("--set") && hasValue) {
                options.sets << QString::fromLocal8Bit(argv[++i]);
            } else if (arg == QLatin1String("--test-signal")) {
                options.testSignal = true;
            } else if (arg == QLatin1String("--monitor")) {
                monitor = true;
            } else if (arg == QLatin1String("--report") && hasValue) {
                options.reportPath = QFileInfo(QString::fromLocal8Bit(argv[++i])).absoluteFilePath();
            } else if (arg == QLatin1String("--clean")) {
                options.clean = true;
            } else if (arg == QLatin1String("--verbose")) {
                options.verbose = true;
            } else if (arg.startsWith(QLatin1String("--"))) {
                fprintf(stderr, "unknown option %s (VrecordQt6 --cli help)\n", qPrintable(arg));
                return 2;
            } else {
                started = true;
                command << arg;
            }
        }
        const QString verb = command.value(0);
        if (options.testSignal || verb == QLatin1String("run") || verb == QLatin1String("matrix")) {
            options.scratch = true;   // automated runs never change the user's settings
        }
        if (options.scratch) {
            // a copy of the settings: sessions save into it, the original stays
            const QString source = configPath.isEmpty() ? QDir::home().filePath(QStringLiteral(".vrecord.conf")) : configPath;
            // one per run: runs side by side never share it
            const QString copy = QDir(Platform::stateDir(packageRoot))
                                     .filePath(QStringLiteral("VrecordQt6-cli-%1.conf").arg(QCoreApplication::applicationPid()));
            QFile::remove(copy);
            if (QFileInfo::exists(source)) {
                QFile::copy(source, copy);
                QFile(copy).setPermissions(QFile::ReadOwner | QFile::WriteOwner);
            }
            configPath = copy;
            // and a session log of its own: the user's last session keeps its log
            BackendController::setSessionLogName(QStringLiteral("VrecordQt6-backend-cli.log"));
        }
        if (!configPath.isEmpty()) {
            MainWindow::setConfigPathOverride(configPath);
        }
        if (options.testSignal) {
            BackendController::setSessionArguments({QStringLiteral("-s")});
        }
        if (!monitor) {
            qputenv("VRECORD_HEADLESS", "1");   // no player window: the session ends on its own
        }
        MainWindow::setCliMode(true);
        writeLog(QStringLiteral("cli: %1").arg(command.join(QLatin1Char(' '))));
        MainWindow window(packageRoot);
        if (cliShow) {
            window.show();
        }
        const int result = window.runCli(command, options);
        if (options.scratch) {
            QFile::remove(configPath);
            QFile::remove(configPath + QStringLiteral(".bak"));   // the backup each save keeps
        }
        return result;
    }

    bool selfTestMode = false;
    QString startTab;
    QString updateTestApi;
    bool updateTestExpectFail = false;
    bool updateTestApply = false;
    QString screenshotFolder;
    for (int i = 1; i < argc; ++i) {
        if (QByteArray(argv[i]) == QByteArray("--self-test")) {
            selfTestMode = true;
        } else if (QByteArray(argv[i]) == QByteArray("--screenshots") && i + 1 < argc) {
            screenshotFolder = QString::fromLocal8Bit(argv[++i]);
        } else if (QByteArray(argv[i]) == QByteArray("--tab") && i + 1 < argc) {
            startTab = QString::fromLocal8Bit(argv[++i]);
        } else if (QByteArray(argv[i]) == QByteArray("--update-test") && i + 1 < argc) {
            updateTestApi = QString::fromLocal8Bit(argv[++i]);
        } else if (QByteArray(argv[i]) == QByteArray("--expect-fail")) {
            updateTestExpectFail = true;
        } else if (QByteArray(argv[i]) == QByteArray("--apply")) {
            updateTestApply = true;
        }
    }
    if (selfTestMode || !screenshotFolder.isEmpty()) {
        BackendController::setSessionLogName(QStringLiteral("VrecordQt6-backend-selftest.log"));
    }
    // --update-test <release JSON url> [--expect-fail] [--apply]: the updater
    // end to end without a window - check, download, SHA256 verify, unpack
    // (portable); --apply then starts the real install helper. Report:
    // VrecordQt6-update-test.log; exit 0 when the outcome is the expected one.
    if (!updateTestApi.isEmpty()) {
        qputenv("VRECORD_UPDATE_API", updateTestApi.toUtf8());
        QFile reportFile(QDir(Platform::stateDir(packageRoot)).filePath(QStringLiteral("VrecordQt6-update-test.log")));
        reportFile.open(QIODevice::WriteOnly | QIODevice::Text | QIODevice::Truncate);
        QTextStream report(&reportFile);
        const auto say = [&report](const QString& line) { report << line << '\n'; report.flush(); };
        UpdateManager updates(packageRoot);
        say(QStringLiteral("version=%1 kind=%2 api=%3").arg(UpdateManager::currentVersion(), updates.installKind(), updateTestApi));
        bool succeeded = false;
        QEventLoop loop;
        QObject::connect(&updates, &UpdateManager::checkFinished, &loop,
                         [&](bool ok, bool available, const UpdateInfo& info, const QString& message) {
            say(QStringLiteral("check ok=%1 available=%2 tag=%3 asset=%4: %5")
                    .arg(int(ok)).arg(int(available)).arg(info.tag, info.assetName, message));
            if (ok && available) {
                updates.download(info);
            } else {
                loop.quit();
            }
        });
        QObject::connect(&updates, &UpdateManager::downloadFinished, &loop, [&](bool ok, const QString& message) {
            say(QStringLiteral("download ok=%1: %2").arg(int(ok)).arg(message));
            succeeded = ok;
            if (ok && updateTestApply) {
                QString error;
                const bool started = updates.launchInstall(QCoreApplication::applicationPid(), false, &error);
                say(QStringLiteral("apply started=%1 %2").arg(int(started)).arg(error));
                say(QStringLiteral("apply-log=%1").arg(QDir::fromNativeSeparators(updates.applyLogPath())));
                succeeded = started;
            }
            loop.quit();
        });
        QTimer::singleShot(0, &updates, [&updates] { updates.check(true); });
        QTimer::singleShot(600000, &loop, [&] { say(QStringLiteral("timed out")); loop.quit(); });
        loop.exec();
        const bool expected = updateTestExpectFail ? !succeeded : succeeded;
        say(QStringLiteral("%1: update %2 (expected %3)")
                .arg(expected ? QStringLiteral("PASS") : QStringLiteral("FAIL"),
                     succeeded ? QStringLiteral("succeeded") : QStringLiteral("refused/failed"),
                     updateTestExpectFail ? QStringLiteral("refusal") : QStringLiteral("success")));
        return expected ? 0 : 1;
    }
    // --screenshots <folder>: one PNG per tab, default settings, no hardware
    // use (test mode: nothing is started); exit 0 when every tab was saved
    if (!screenshotFolder.isEmpty()) {
        BackendController::setTestMode(true);
        MainWindow window(packageRoot);
        const QStringList saved = window.saveScreenshots(screenshotFolder);
        for (const QString& path : saved) {
            writeLog(QStringLiteral("screenshot: %1").arg(QDir::toNativeSeparators(path)));
        }
        return saved.isEmpty() ? 1 : 0;
    }
    if (selfTestMode) {
        // test mode BEFORE the window exists: its constructor must not start
        // the live preview (CI: no card) or anything the self-test drives
        BackendController::setTestMode(true);
        QFile::remove(QDir(Platform::stateDir(appDir)).filePath(QStringLiteral("VrecordQt6-selftest-trace.log")));
        writeLog(QStringLiteral("self-test: constructing window"));
        MainWindow window(packageRoot);
        writeLog(QStringLiteral("self-test: running checks"));
        const QStringList results = window.runSelfTest();
        int failures = 0;
        QFile reportFile(QDir(Platform::stateDir(packageRoot)).filePath(QStringLiteral("VrecordQt6-selftest.log")));
        reportFile.open(QIODevice::WriteOnly | QIODevice::Text | QIODevice::Truncate);
        QTextStream report(&reportFile);
        for (const QString& line : results) {
            report << line << '\n';
            if (line.startsWith(QStringLiteral("FAIL"))) {
                ++failures;
            }
        }
        writeLog(QStringLiteral("self-test complete: %1 failures").arg(failures));
        return failures == 0 ? 0 : 1;
    }

    MainWindow window(packageRoot);
    writeLog(QStringLiteral("window_constructed"));
    if (!startTab.isEmpty()) {
        window.selectTab(startTab);
    }
    window.show();
    window.setWindowState((window.windowState() & ~Qt::WindowMinimized) | Qt::WindowActive);
    window.raise();
    window.activateWindow();
    if (const QScreen* screen = QGuiApplication::primaryScreen()) {
        const QRect available = screen->availableGeometry();
        const QRect frame = window.frameGeometry();
        window.move(available.center() - frame.center());
    }
    QTimer::singleShot(0, [&window, writeLog] {
        window.showNormal();
        window.raise();
        window.activateWindow();
        if (const QScreen* screen = QGuiApplication::primaryScreen()) {
            const QRect available = screen->availableGeometry();
            const QRect frame = window.frameGeometry();
            window.move(available.center() - frame.center());
        }
        writeLog(QStringLiteral("window_shown"));
    });
    writeLog(QStringLiteral("enter_event_loop"));
    return app.exec();
}
