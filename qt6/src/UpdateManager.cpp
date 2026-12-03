#include "UpdateManager.h"

#include <cstdio>

#include <QDesktopServices>
#include <QSysInfo>

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QProcess>
#include <QRegularExpression>
#include <QStandardPaths>

#ifndef VRECORD_VERSION
#define VRECORD_VERSION "0"
#endif
#ifndef VRECORD_UPDATE_REPO
#define VRECORD_UPDATE_REPO "harrypm/vrecord"
#endif

namespace {
// the release asset that installs this copy: name prefix and suffix (the
// GTK packages share the suffixes on macOS / Linux, so the prefix matters)
#if defined(Q_OS_WIN)
const QString kAssetPrefix = QStringLiteral("vrecord-qt6_");
const QString kSetupSuffix = QStringLiteral("_windows_x86_64_setup.exe");
const QString kPortableSuffix = QStringLiteral("_windows_x86_64_portable.zip");
const QString kPlatformName = QStringLiteral("Windows");
#elif defined(Q_OS_MACOS)
// "vrecord Qt6.app" for this machine's architecture, zipped
const QString kAssetPrefix = QStringLiteral("vrecord-qt6_");
const QString kSetupSuffix = QStringLiteral("_macos_%1.app.zip")
                                 .arg(QSysInfo::currentCpuArchitecture() == QStringLiteral("arm64") ? QStringLiteral("arm64") : QStringLiteral("x86_64"));
const QString kPortableSuffix = kSetupSuffix;
const QString kPlatformName = QStringLiteral("macOS");
#else
// the vrecord-qt6 .deb, named after dpkg's architecture; run from the
// AppImage ("portable"), the AppImage, named after uname's
const QString kAssetPrefix = QStringLiteral("vrecord-qt6_");
const QString kSetupSuffix = QStringLiteral("_linux_%1.deb")
                                 .arg(QSysInfo::currentCpuArchitecture() == QStringLiteral("arm64") ? QStringLiteral("arm64") : QStringLiteral("amd64"));
const QString kPortableSuffix = QStringLiteral("_linux_%1.AppImage")
                                    .arg(QSysInfo::currentCpuArchitecture() == QStringLiteral("arm64") ? QStringLiteral("aarch64") : QStringLiteral("x86_64"));
const QString kPlatformName = QStringLiteral("Linux");
#endif
const QString kSumsName = QStringLiteral("SHA256SUMS.txt");

#ifdef Q_OS_WIN
// PowerShell single-quoted literal (the Windows install helper script)
QString psQuote(const QString& text) {
    return QLatin1Char('\'') + QString(text).replace(QLatin1Char('\''), QStringLiteral("''")) + QLatin1Char('\'');
}
#endif

QString sha256OfFile(const QString& path) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        return QString();
    }
    QCryptographicHash hash(QCryptographicHash::Sha256);
    while (!file.atEnd()) {
        hash.addData(file.read(4 * 1024 * 1024));
    }
    return QString::fromLatin1(hash.result().toHex());
}
}  // namespace

UpdateManager::UpdateManager(const QString& packageRoot, QObject* parent)
    : QObject(parent)
    , m_packageRoot(packageRoot) {
#if defined(Q_OS_LINUX)
    // the AppImage runtime names the running AppImage in APPIMAGE; its
    // settings stay in the user's (the package itself is read-only)
    m_portable = !qEnvironmentVariable("APPIMAGE").isEmpty();
    if (false) {
#else
    // the portable zip carries portable.txt; the installer removes it
    m_portable = QFileInfo::exists(QDir(packageRoot).filePath(QStringLiteral("portable.txt")));
    if (m_portable) {
#endif
        // portable: settings travel with the package
        m_settings = std::make_unique<QSettings>(QDir(packageRoot).filePath(QStringLiteral("vrecord-qt6-update.ini")), QSettings::IniFormat);
    } else {
        m_settings = std::make_unique<QSettings>(QStringLiteral("vrecord"), QStringLiteral("vrecord-qt6"));
    }
    m_network = new QNetworkAccessManager(this);
}

UpdateManager::~UpdateManager() {
    cancel();
}

QString UpdateManager::currentVersion() {
    return QStringLiteral(VRECORD_VERSION);
}

QString UpdateManager::repository() {
    return QStringLiteral(VRECORD_UPDATE_REPO);
}

// the version part of a tag or VERSION: "qt6-v1.2.3" / "v1.2.3" -> "1.2.3"
// (the "6" of a flavour prefix is not a version digit)
QString UpdateManager::versionPart(const QString& text) {
    static const QRegularExpression flavour(QStringLiteral("^[A-Za-z][A-Za-z0-9]*-(?=v?\\d)"));
    QString version = text.trimmed();
    version.remove(flavour);
    if (version.startsWith(QLatin1Char('v')) || version.startsWith(QLatin1Char('V'))) {
        version.remove(0, 1);
    }
    return version;
}

// date versions (2026-11-25, the scheme before 1.0.0) are older than any
// semantic version: the first group decides (>= 1000 = a year)
int UpdateManager::compareVersions(const QString& a, const QString& b) {
    static const QRegularExpression digits(QStringLiteral("\\d+"));
    const auto parts = [](const QString& text) {
        QList<qlonglong> values;
        auto it = digits.globalMatch(versionPart(text));
        while (it.hasNext()) {
            values << it.next().captured(0).toLongLong();
        }
        return values;
    };
    const QList<qlonglong> left = parts(a);
    const QList<qlonglong> right = parts(b);
    const bool leftDate = !left.isEmpty() && left.first() >= 1000;
    const bool rightDate = !right.isEmpty() && right.first() >= 1000;
    if (leftDate != rightDate) {
        return leftDate ? -1 : 1;
    }
    const qsizetype count = qMax(left.size(), right.size());
    for (qsizetype i = 0; i < count; ++i) {
        const qlonglong l = i < left.size() ? left.at(i) : 0;
        const qlonglong r = i < right.size() ? right.at(i) : 0;
        if (l != r) {
            return l < r ? -1 : 1;
        }
    }
    return 0;
}

QString UpdateManager::expectedSha256(const QByteArray& sums, const QString& assetName) {
    static const QRegularExpression line(QStringLiteral("^([0-9a-fA-F]{64})\\s+\\*?(.+)$"));
    for (const QByteArray& raw : sums.split('\n')) {
        const QString text = QString::fromUtf8(raw).trimmed();
        const auto match = line.match(text);
        if (match.hasMatch() && match.captured(2).trimmed() == assetName) {
            return match.captured(1).toLower();
        }
    }
    return QString();
}

bool UpdateManager::parseRelease(const QByteArray& json, bool portable, UpdateInfo* info, QString* message) {
    QJsonParseError parseError{};
    const QJsonDocument document = QJsonDocument::fromJson(json, &parseError);
    if (parseError.error != QJsonParseError::NoError || (!document.isObject() && !document.isArray())) {
        *message = QStringLiteral("The release information could not be read (%1).").arg(parseError.errorString());
        return false;
    }
    QJsonObject release;
    if (document.isArray()) {
        // the release list: the newest published (not draft, not
        // pre-release) Qt6 release - tag v<version>; GTK releases
        // (v<date>-gtk) follow the upstream script and are never offered
        static const QRegularExpression qt6Tag(QStringLiteral("^v\\d"), QRegularExpression::CaseInsensitiveOption);
        for (const QJsonValue& value : document.array()) {
            const QJsonObject candidate = value.toObject();
            const QString tag = candidate.value(QStringLiteral("tag_name")).toString();
            if (candidate.value(QStringLiteral("draft")).toBool() || candidate.value(QStringLiteral("prerelease")).toBool()
                || !qt6Tag.match(tag).hasMatch() || tag.endsWith(QStringLiteral("-gtk"), Qt::CaseInsensitive)) {
                continue;
            }
            if (release.isEmpty() || compareVersions(tag, release.value(QStringLiteral("tag_name")).toString()) > 0) {
                release = candidate;
            }
        }
        if (release.isEmpty()) {
            *message = QStringLiteral("No published Qt6 release was found.");
            return false;
        }
    } else {
        release = document.object();   // one release (a test feed, or an older API)
        // a GTK release is never this copy's update, wherever it came from
        if (release.value(QStringLiteral("tag_name")).toString().endsWith(QStringLiteral("-gtk"), Qt::CaseInsensitive)) {
            *message = QStringLiteral("Release %1 is a GTK release - the Qt6 app only takes Qt6 releases.")
                           .arg(release.value(QStringLiteral("tag_name")).toString());
            return false;
        }
    }
    if (release.value(QStringLiteral("draft")).toBool() || release.value(QStringLiteral("prerelease")).toBool()) {
        *message = QStringLiteral("The latest release is not published yet.");
        return false;
    }
    UpdateInfo result;
    result.tag = release.value(QStringLiteral("tag_name")).toString();
    result.title = release.value(QStringLiteral("name")).toString();
    result.notes = release.value(QStringLiteral("body")).toString();
    result.pageUrl = QUrl(release.value(QStringLiteral("html_url")).toString());
    if (result.tag.isEmpty()) {
        *message = QStringLiteral("The release information has no tag.");
        return false;
    }
    const QString suffix = portable ? kPortableSuffix : kSetupSuffix;
    for (const QJsonValue& value : release.value(QStringLiteral("assets")).toArray()) {
        const QJsonObject asset = value.toObject();
        const QString name = asset.value(QStringLiteral("name")).toString();
        const QUrl url(asset.value(QStringLiteral("browser_download_url")).toString());
        if (name.startsWith(kAssetPrefix) && name.endsWith(suffix)) {
            result.assetName = name;
            result.assetUrl = url;
            result.assetSize = asset.value(QStringLiteral("size")).toInteger();
        } else if (name == kSumsName) {
            result.sumsUrl = url;
        }
    }
    if (!result.assetUrl.isValid() || result.assetName.isEmpty()) {
        *message = QStringLiteral("Release %1 has no %2 %3 package (%4*%5).")
                       .arg(result.tag, portable ? QStringLiteral("portable") : QStringLiteral("installer"), kPlatformName, kAssetPrefix, suffix);
        return false;
    }
    if (!result.sumsUrl.isValid()) {
        *message = QStringLiteral("Release %1 has no %2 - an unverified update is never installed.").arg(result.tag, kSumsName);
        return false;
    }
    *info = result;
    return true;
}

UpdateManager::Mode UpdateManager::mode() const {
    const int value = m_settings->value(QStringLiteral("update/mode"), int(Mode::Notify)).toInt();
    return value == int(Mode::Off) ? Mode::Off : value == int(Mode::Auto) ? Mode::Auto : Mode::Notify;
}

void UpdateManager::setMode(Mode mode) {
    m_settings->setValue(QStringLiteral("update/mode"), int(mode));
}

bool UpdateManager::checkDue() const {
    const QDateTime last = m_settings->value(QStringLiteral("update/lastCheck")).toDateTime();
    return !last.isValid() || last.secsTo(QDateTime::currentDateTimeUtc()) > 20 * 3600;
}

QString UpdateManager::skippedTag() const {
    return m_settings->value(QStringLiteral("update/skipped")).toString();
}

void UpdateManager::setSkippedTag(const QString& tag) {
    m_settings->setValue(QStringLiteral("update/skipped"), tag);
}

QUrl UpdateManager::apiUrl() const {
    const QString overrideUrl = qEnvironmentVariable("VRECORD_UPDATE_API");
    if (!overrideUrl.isEmpty()) {
        return QUrl(overrideUrl);
    }
    // the release LIST: Qt6 releases (v1.2.3) and GTK releases
    // (v2026.11.26-gtk) share the repository, so "latest" could be a GTK
    // one; parseRelease picks the newest published Qt6 release
    const QString repo = m_settings->value(QStringLiteral("update/repo"), repository()).toString();
    return QUrl(QStringLiteral("https://api.github.com/repos/%1/releases?per_page=50").arg(repo));
}

QString UpdateManager::workDir(const QString& tag) const {
    QString safeTag = tag;
    safeTag.replace(QRegularExpression(QStringLiteral("[^0-9A-Za-z._-]")), QStringLiteral("_"));
    return QDir(QStandardPaths::writableLocation(QStandardPaths::TempLocation))
        .filePath(QStringLiteral("vrecord-update/%1").arg(safeTag));
}

QString UpdateManager::applyLogPath() const {
    return QDir(workDir(m_info.tag)).filePath(QStringLiteral("apply-update.log"));
}

QNetworkReply* UpdateManager::get(const QUrl& url, bool api) {
    QNetworkRequest request(url);
    request.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("vrecord-updater/%1").arg(currentVersion()));
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
    // inactivity timeout: a stalled connection fails instead of hanging
    request.setTransferTimeout(api ? 30000 : 120000);
    if (api) {
        request.setRawHeader("Accept", "application/vnd.github+json");
    }
    return m_network->get(request);
}

void UpdateManager::check(bool userInitiated) {
    if (isBusy()) {
        emit checkFinished(false, false, UpdateInfo(), QStringLiteral("An update check or download is already running."));
        return;
    }
    m_settings->setValue(QStringLiteral("update/lastCheck"), QDateTime::currentDateTimeUtc());
    m_reply = get(apiUrl(), true);
    connect(m_reply, &QNetworkReply::finished, this, [this, userInitiated] {
        QNetworkReply* reply = m_reply;
        m_reply = nullptr;
        reply->deleteLater();
        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        if (reply->error() != QNetworkReply::NoError) {
            const QString message = status == 404
                ? QStringLiteral("No published release was found for %1.").arg(repository())
                : QStringLiteral("Could not check for updates: %1").arg(reply->errorString());
            emit checkFinished(false, false, UpdateInfo(), message);
            return;
        }
        UpdateInfo info;
        QString message;
        if (!parseRelease(reply->readAll(), m_portable, &info, &message)) {
            emit checkFinished(false, false, UpdateInfo(), message);
            return;
        }
        if (compareVersions(info.tag, currentVersion()) <= 0) {
            emit checkFinished(true, false, info, QStringLiteral("vrecord %1 is up to date (latest release: %2).").arg(currentVersion(), info.tag));
            return;
        }
        if (!userInitiated && info.tag == skippedTag()) {
            emit checkFinished(true, false, info, QStringLiteral("Update %1 is available (skipped).").arg(info.tag));
            return;
        }
        emit checkFinished(true, true, info, QStringLiteral("vrecord %1 is available (this copy: %2).").arg(info.tag, currentVersion()));
    });
}

void UpdateManager::download(const UpdateInfo& info) {
    if (isBusy()) {
        emit downloadFinished(false, QStringLiteral("An update check or download is already running."));
        return;
    }
    m_ready = false;
    m_info = info;
    m_assetPath.clear();
    m_stagingDir.clear();
    if (!QDir().mkpath(workDir(info.tag))) {
        finishDownload(false, QStringLiteral("Could not create %1.").arg(QDir::toNativeSeparators(workDir(info.tag))));
        return;
    }
    fetchSums();
}

void UpdateManager::fetchSums() {
    m_reply = get(m_info.sumsUrl, false);
    connect(m_reply, &QNetworkReply::finished, this, [this] {
        QNetworkReply* reply = m_reply;
        m_reply = nullptr;
        reply->deleteLater();
        if (reply->error() != QNetworkReply::NoError) {
            finishDownload(false, QStringLiteral("Could not download %1: %2").arg(kSumsName, reply->errorString()));
            return;
        }
        const QString expected = expectedSha256(reply->readAll(), m_info.assetName);
        if (expected.isEmpty()) {
            finishDownload(false, QStringLiteral("%1 has no checksum for %2 - not installing an unverified update.").arg(kSumsName, m_info.assetName));
            return;
        }
        // already downloaded (an earlier session): verify instead of fetching again
        const QString finalPath = QDir(workDir(m_info.tag)).filePath(m_info.assetName);
        if (QFileInfo::exists(finalPath) && sha256OfFile(finalPath) == expected) {
            m_assetPath = finalPath;
            verifyAsset(expected);
            return;
        }
        fetchAsset(expected);
    });
}

void UpdateManager::fetchAsset(const QString& expectedSha) {
    const QString partPath = QDir(workDir(m_info.tag)).filePath(m_info.assetName + QStringLiteral(".part"));
    m_assetFile = new QFile(partPath, this);
    if (!m_assetFile->open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        const QString message = QStringLiteral("Could not write %1: %2").arg(QDir::toNativeSeparators(partPath), m_assetFile->errorString());
        delete m_assetFile;
        m_assetFile = nullptr;
        finishDownload(false, message);
        return;
    }
    m_reply = get(m_info.assetUrl, false);
    connect(m_reply, &QNetworkReply::readyRead, this, [this] {
        if (m_reply && m_assetFile) {
            m_assetFile->write(m_reply->readAll());
        }
    });
    connect(m_reply, &QNetworkReply::downloadProgress, this, [this](qint64 received, qint64 total) {
        emit downloadProgress(received, total > 0 ? total : m_info.assetSize);
    });
    connect(m_reply, &QNetworkReply::finished, this, [this, expectedSha, partPath] {
        QNetworkReply* reply = m_reply;
        m_reply = nullptr;
        reply->deleteLater();
        if (m_assetFile) {
            m_assetFile->write(reply->readAll());
            m_assetFile->close();
            delete m_assetFile;
            m_assetFile = nullptr;
        }
        if (reply->error() != QNetworkReply::NoError) {
            QFile::remove(partPath);
            finishDownload(false, QStringLiteral("Download failed: %1").arg(reply->errorString()));
            return;
        }
        const QString finalPath = QDir(workDir(m_info.tag)).filePath(m_info.assetName);
        QFile::remove(finalPath);
        if (!QFile::rename(partPath, finalPath)) {
            finishDownload(false, QStringLiteral("Could not save %1.").arg(QDir::toNativeSeparators(finalPath)));
            return;
        }
        m_assetPath = finalPath;
        verifyAsset(expectedSha);
    });
}

void UpdateManager::verifyAsset(const QString& expectedSha) {
    const QString actual = sha256OfFile(m_assetPath);
    if (actual != expectedSha) {
        QFile::remove(m_assetPath);
        finishDownload(false, QStringLiteral("Checksum mismatch for %1 (expected %2, got %3) - the download was deleted.")
                                  .arg(m_info.assetName, expectedSha.left(16), actual.left(16)));
        return;
    }
#ifdef Q_OS_WIN
    if (m_portable) {
        stagePortable();
    } else {
#else
    {
#endif
        finishDownload(true, QStringLiteral("%1 downloaded and verified.").arg(m_info.assetName));
    }
}

void UpdateManager::stagePortable() {
    // Windows 10+ ships bsdtar, which reads zip archives
    m_stagingDir = QDir(workDir(m_info.tag)).filePath(QStringLiteral("package"));
    QDir(m_stagingDir).removeRecursively();
    QDir().mkpath(m_stagingDir);
    const QString tar = QDir(qEnvironmentVariable("SystemRoot", QStringLiteral("C:\\Windows"))).filePath(QStringLiteral("System32/tar.exe"));
    m_stageProcess = new QProcess(this);
    m_stageProcess->setProcessChannelMode(QProcess::MergedChannels);
    connect(m_stageProcess, &QProcess::finished, this, [this](int exitCode, QProcess::ExitStatus status) {
        const QString output = QString::fromLocal8Bit(m_stageProcess->readAll()).trimmed();
        m_stageProcess->deleteLater();
        m_stageProcess = nullptr;
        // the Qt6 package's app is Vrecord.exe (VrecordQt6.exe in a combined
        // development folder)
        const QDir staged(m_stagingDir);
        const bool complete = (QFileInfo::exists(staged.filePath(QStringLiteral("Vrecord.exe")))
                               || QFileInfo::exists(staged.filePath(QStringLiteral("VrecordQt6.exe"))))
            && QFileInfo::exists(staged.filePath(QStringLiteral("vrecord")));
        if (status != QProcess::NormalExit || exitCode != 0 || !complete) {
            finishDownload(false, QStringLiteral("Could not unpack %1 (tar exit %2) %3").arg(m_info.assetName).arg(exitCode).arg(output.left(300)));
            return;
        }
        finishDownload(true, QStringLiteral("%1 downloaded, verified and unpacked.").arg(m_info.assetName));
    });
    connect(m_stageProcess, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart && m_stageProcess) {
            m_stageProcess->deleteLater();
            m_stageProcess = nullptr;
            finishDownload(false, QStringLiteral("Could not start tar.exe to unpack the update."));
        }
    });
    m_stageProcess->start(tar, {QStringLiteral("-xf"), QDir::toNativeSeparators(m_assetPath),
                                QStringLiteral("-C"), QDir::toNativeSeparators(m_stagingDir)});
}

void UpdateManager::finishDownload(bool ok, const QString& message) {
    m_ready = ok;
    emit downloadFinished(ok, message);
}

void UpdateManager::cancel() {
    if (m_reply) {
        QNetworkReply* reply = m_reply;
        m_reply = nullptr;
        reply->disconnect(this);
        reply->abort();
        reply->deleteLater();
    }
    if (m_assetFile) {
        m_assetFile->close();
        m_assetFile->remove();
        delete m_assetFile;
        m_assetFile = nullptr;
    }
    if (m_stageProcess) {
        m_stageProcess->disconnect(this);
        m_stageProcess->kill();
        m_stageProcess->waitForFinished(2000);
        delete m_stageProcess;
        m_stageProcess = nullptr;
    }
}

bool UpdateManager::launchInstall(qint64 processId, bool relaunch, QString* error) {
    if (!m_ready || m_assetPath.isEmpty()) {
        *error = QStringLiteral("No verified update is ready.");
        return false;
    }
#ifndef Q_OS_WIN
    // macOS / Linux: the verified package is handed to the system (the
    // Finder unpacks the .app.zip next to it, the software installer takes
    // the .deb); vrecord quits so its files can be replaced
    Q_UNUSED(processId);
#if defined(Q_OS_LINUX)
    if (m_portable) {
        // the AppImage: the new file takes the running one's place (a rename:
        // the running copy stays mapped until vrecord quits), then starts
        const QString target = qEnvironmentVariable("APPIMAGE");
        const QString staged = target + QStringLiteral(".update");
        QFile::remove(staged);
        if (!QFile::copy(m_assetPath, staged)
            || !QFile::setPermissions(staged, QFile::permissions(staged) | QFileDevice::ExeOwner | QFileDevice::ExeGroup
                                                  | QFileDevice::ExeOther | QFileDevice::ReadOwner | QFileDevice::WriteOwner)
            || std::rename(QFile::encodeName(staged).constData(), QFile::encodeName(target).constData()) != 0) {
            QFile::remove(staged);
            *error = QStringLiteral("Could not replace %1 (is its folder writable?) - the new AppImage is %2.")
                         .arg(QDir::toNativeSeparators(target), QDir::toNativeSeparators(m_assetPath));
            return false;
        }
        if (relaunch) {
            QProcess::startDetached(target, {});
        }
        return true;
    }
#endif
    Q_UNUSED(relaunch);
    if (!QDesktopServices::openUrl(QUrl::fromLocalFile(m_assetPath))) {
        *error = QStringLiteral("Could not open %1 - install it by hand.").arg(QDir::toNativeSeparators(m_assetPath));
        return false;
    }
    return true;
#else
    const QString dir = workDir(m_info.tag);
    // a fresh log: an old run's "done" must not pass for this one
    QFile::remove(applyLogPath());
    const QString root = QDir::toNativeSeparators(QDir(m_packageRoot).absolutePath());
    // restart the app under the name it runs as (Vrecord.exe in the Qt6
    // package; VrecordQt6.exe in a combined development folder)
    const QString exe = root + QLatin1Char('\\') + QFileInfo(QCoreApplication::applicationFilePath()).fileName();
    QStringList script;
    script << QStringLiteral("$ErrorActionPreference = 'Continue'")
           << QStringLiteral("$log = %1").arg(psQuote(QDir::toNativeSeparators(applyLogPath())))
           << QStringLiteral("function Log($m) { Add-Content -LiteralPath $log -Value ((Get-Date -Format s) + ' ' + $m) }")
           << QStringLiteral("Log 'vrecord update %1 (%2): waiting for process %3 to exit'").arg(m_info.tag, installKind()).arg(processId)
           << QStringLiteral("Wait-Process -Id %1 -Timeout 180 -ErrorAction SilentlyContinue").arg(processId)
           << QStringLiteral("Start-Sleep -Milliseconds 800");
    if (m_portable) {
        // copy the unpacked package over this one; files the zip does not
        // carry (user settings, logs) stay. Retries cover late file releases.
        // robocopy by full path through Start-Process: the environment vrecord
        // was started from may lack System32 on PATH or PATHEXT (MSYS), and
        // then `& robocopy` is "a document"; a missing exit code is a failure
        // (in PowerShell `$null -lt 8` is true)
        const QString robocopyArgs = QStringLiteral("\"%1\" \"%2\" /E /R:2 /W:1 /NFL /NDL /NJH /NJS /NP")
                                         .arg(QDir::toNativeSeparators(m_stagingDir), root);
        script << QStringLiteral("$robocopy = Join-Path $env:SystemRoot 'System32\\robocopy.exe'")
               << QStringLiteral("$ok = $false")
               << QStringLiteral("for ($i = 0; $i -lt 10 -and -not $ok; $i++) {")
               << QStringLiteral("  $code = $null")
               << QStringLiteral("  try { $code = (Start-Process -FilePath $robocopy -ArgumentList %1 -Wait -PassThru -WindowStyle Hidden).ExitCode } catch { Log ('robocopy failed to start: ' + $_) }")
                      .arg(psQuote(robocopyArgs))
               << QStringLiteral("  Log ('robocopy exit ' + $code)")
               << QStringLiteral("  if ($null -ne $code -and $code -lt 8) { $ok = $true } else { Start-Sleep -Seconds 2 }")
               << QStringLiteral("}")
               << QStringLiteral("Log ('portable files copied: ' + $ok)")
               << QStringLiteral("if ($ok) { Remove-Item -LiteralPath %1 -Recurse -Force -ErrorAction SilentlyContinue }").arg(psQuote(QDir::toNativeSeparators(m_stagingDir)));
    } else {
        // NSIS: /D= must be last and unquoted - one verbatim argument string
        script << QStringLiteral("$p = Start-Process -FilePath %1 -ArgumentList %2 -Wait -PassThru")
                      .arg(psQuote(QDir::toNativeSeparators(m_assetPath)), psQuote(QStringLiteral("/S /D=") + root))
               << QStringLiteral("Log ('setup exit code ' + $p.ExitCode)");
    }
    if (relaunch) {
        script << QStringLiteral("if (Test-Path -LiteralPath %1) { Start-Process -FilePath %1; Log 'relaunched' }").arg(psQuote(exe));
    }
    script << QStringLiteral("Log 'done'");

    const QString scriptPath = QDir(dir).filePath(QStringLiteral("apply-update.ps1"));
    QFile file(scriptPath);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        *error = QStringLiteral("Could not write %1.").arg(QDir::toNativeSeparators(scriptPath));
        return false;
    }
    // UTF-8 with BOM: Windows PowerShell 5.1 reads non-ASCII paths correctly
    file.write("\xEF\xBB\xBF");
    file.write(script.join(QStringLiteral("\r\n")).toUtf8());
    file.write("\r\n");
    file.close();
    // full path: the inherited PATH may lack System32
    const QString powershell = QDir(qEnvironmentVariable("SystemRoot", QStringLiteral("C:\\Windows")))
                                   .filePath(QStringLiteral("System32/WindowsPowerShell/v1.0/powershell.exe"));
    const bool started = QProcess::startDetached(
        QDir::toNativeSeparators(powershell),
        {QStringLiteral("-NoProfile"), QStringLiteral("-NonInteractive"), QStringLiteral("-ExecutionPolicy"), QStringLiteral("Bypass"),
         QStringLiteral("-WindowStyle"), QStringLiteral("Hidden"), QStringLiteral("-File"), QDir::toNativeSeparators(scriptPath)});
    if (!started) {
        *error = QStringLiteral("Could not start PowerShell to apply the update.");
    }
    return started;
#endif
}
