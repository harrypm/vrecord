#include "MainWindow.h"
#include "UvcCapture.h"
#include "UvcControls.h"
#include "scopes/ScopeFeed.h"
#include "scopes/ScopeHub.h"
#include "scopes/ScopeRenderers.h"
#include "scopes/ScopeWidgets.h"

#include <QSysInfo>

#include "Platform.h"
#include <cstdio>

#include "DeckLinkDiscovery.h"
#include "PlayoutConversion.h"
#include "LevelMeter.h"
#include "VideoView.h"
#include "VrecordOptions.h"
#include "Wss.h"
#include "DeckControl.h"
#include "MisrcStopLink.h"
#include <QDateTime>
#include <QTcpServer>
#include <QTcpSocket>

#include <QAbstractItemView>
#include <cmath>
#include <QApplication>
#include <QUrl>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QMimeData>
#include <QCloseEvent>
#include <QCheckBox>
#include <QComboBox>
#include <QDir>
#include <QFile>
#include <QHash>
#include <QFileDialog>
#include <QFontDatabase>
#include <QFrame>
#include <QKeyEvent>
#include <QWheelEvent>
#include <QFontMetrics>
#include <QFormLayout>
#include <QGuiApplication>
#include <QGridLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QProgressBar>
#include <QPlainTextEdit>
#include <QPair>
#include <QPixmap>
#include <QPushButton>
#include <QRadioButton>
#include <QSettings>
#include <QScopeGuard>
#include <QSlider>
#include <QSpinBox>
#include <QStandardItemModel>
#include <QSplitter>
#include <QStyleFactory>
#include <QStyleHints>
#include <QStatusBar>
#include <QTabWidget>
#include <QScreen>
#include <QScrollArea>
#include <QScrollBar>
#include <QSet>
#include <QGuiApplication>
#include <QTextStream>
#include <QTime>
#include <QTimer>
#include <QPainter>
#include <QPainterPath>
#include <QProcess>
#include <QRegularExpression>
#include <QThread>
#include <QVBoxLayout>
#include <QWidget>
#include <QCoreApplication>
#include <QDateTime>
#include <QElapsedTimer>
#include <QTemporaryDir>
#include <QFileInfo>
#include <QProxyStyle>

namespace {
// Transport icons in the tbc-tools (tbc-analyse) style: light grey glyphs
// with a vertical gradient and a dark outline, the same on every platform and
// readable on the dark and light themes. Drawn on a 48-unit grid at 24 and
// 48 px so every transport button carries the same weight.
QIcon transportIcon(QStyle::StandardPixmap pixmap) {
    enum Part { Bar, Left, Right };
    QList<QPair<Part, double>> parts;   // glyph pieces and their left edge (48 grid)
    QList<QRectF> rects;                // square / pause bars / eject base
    QPolygonF eject;
    switch (pixmap) {
    case QStyle::SP_MediaPlay:         parts = {{Right, 15}}; break;
    case QStyle::SP_MediaPause:        rects = {QRectF(14, 11, 7, 26), QRectF(27, 11, 7, 26)}; break;
    case QStyle::SP_MediaStop:         rects = {QRectF(12, 12, 24, 24)}; break;
    case QStyle::SP_ArrowLeft:         parts = {{Left, 12}, {Bar, 31}}; break;            // step back 1
    case QStyle::SP_ArrowRight:        parts = {{Bar, 12}, {Right, 18}}; break;           // step forward 1
    case QStyle::SP_MediaSkipBackward: parts = {{Bar, 5}, {Left, 11}, {Left, 25}}; break; // to start / back 100
    case QStyle::SP_MediaSkipForward:  parts = {{Right, 5}, {Right, 19}, {Bar, 38}}; break;
    case QStyle::SP_MediaSeekBackward: parts = {{Left, 8}, {Left, 24}}; break;           // rewind
    case QStyle::SP_MediaSeekForward:  parts = {{Right, 8}, {Right, 24}}; break;         // fast forward
    case QStyle::SP_CustomBase:                                                         // eject
        eject = QPolygonF{QPointF(24, 9), QPointF(39, 27), QPointF(9, 27)};
        rects = {QRectF(9, 31, 30, 6)};
        break;
    default:
        return {};
    }
    QIcon icon;
    for (const int size : {24, 48}) {
        QPixmap image(size, size);
        image.fill(Qt::transparent);
        QPainter painter(&image);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.scale(size / 48.0, size / 48.0);
        // the glyphs fill the icon like tbc-analyse's (1.25x about the centre)
        painter.translate(24, 24);
        painter.scale(1.25, 1.25);
        painter.translate(-24, -24);
        QPainterPath path;
        for (const auto& part : parts) {
            const double x = part.second;
            if (part.first == Bar) {
                path.addRect(QRectF(x, 11, 5, 26));
            } else if (part.first == Left) {
                path.addPolygon(QPolygonF{QPointF(x, 24), QPointF(x + 16, 11), QPointF(x + 16, 37), QPointF(x, 24)});
            } else {
                path.addPolygon(QPolygonF{QPointF(x + 16, 24), QPointF(x, 11), QPointF(x, 37), QPointF(x + 16, 24)});
            }
        }
        for (const QRectF& rect : rects) {
            path.addRect(rect);
        }
        if (!eject.isEmpty()) {
            path.addPolygon(eject + QPolygonF{eject.first()});
        }
        path.setFillRule(Qt::WindingFill);
        QLinearGradient fill(0, 10, 0, 38);
        fill.setColorAt(0.0, QColor(0xEE, 0xEE, 0xEC));
        fill.setColorAt(1.0, QColor(0xA8, 0xAB, 0xA4));
        painter.setPen(QPen(QColor(0x55, 0x57, 0x53), 1.5, Qt::SolidLine, Qt::SquareCap, Qt::RoundJoin));
        painter.setBrush(fill);
        painter.drawPath(path.simplified());
        painter.end();
        icon.addPixmap(image);
    }
    return icon;
}

// One icon set on every platform: Qt's own (the images QCommonStyle ships in
// QtWidgets), not the platform's - Windows hands out its shell icons and Linux
// the desktop's icon theme, so the same button looked different on each.
// Falls back to the style's icon if this Qt lacks an image.
QIcon builtinIcon(QStyle::StandardPixmap pixmap) {
    // the transport set: drawn, in the tbc-tools look
    const QIcon transport = transportIcon(pixmap);
    if (!transport.isNull()) {
        return transport;
    }
    static const QHash<int, QStringList> files{
        {QStyle::SP_BrowserReload, {QStringLiteral("refresh-24"), QStringLiteral("refresh-32")}},
        {QStyle::SP_DialogSaveButton, {QStringLiteral("standardbutton-save-16"), QStringLiteral("standardbutton-save-32"),
                                       QStringLiteral("standardbutton-save-128")}},
        {QStyle::SP_DirOpenIcon, {QStringLiteral("diropen-16"), QStringLiteral("diropen-32"), QStringLiteral("diropen-128")}},
    };
    QIcon icon;
    for (const QString& name : files.value(pixmap)) {
        const QString path = QStringLiteral(":/qt-project.org/styles/commonstyle/images/%1.png").arg(name);
        if (QFile::exists(path)) {
            icon.addFile(path);
        }
    }
    return icon.isNull() ? QApplication::style()->standardIcon(pixmap) : icon;
}

// Fusion with tab labels that are never clipped: at fractional display
// scaling Fusion sizes tabs a few pixels short and cuts descenders (the g of
// "Config"); every tab gets at least the font's full height plus padding.
class TabPaddingStyle : public QProxyStyle {
public:
    explicit TabPaddingStyle(QStyle* base) : QProxyStyle(base) {
        setObjectName(QStringLiteral("vrecord-tab-padding"));
    }
    QSize sizeFromContents(ContentsType type, const QStyleOption* option, const QSize& size,
                           const QWidget* widget) const override {
        QSize result = QProxyStyle::sizeFromContents(type, option, size, widget);
        if (type == CT_TabBarTab && option) {
            const QFontMetrics metrics = option->fontMetrics;
            const int minimum = metrics.ascent() + metrics.descent() + 14;
            const auto* tab = qstyleoption_cast<const QStyleOptionTab*>(option);
            const bool vertical = tab && (tab->shape == QTabBar::RoundedWest || tab->shape == QTabBar::RoundedEast
                                          || tab->shape == QTabBar::TriangularWest || tab->shape == QTabBar::TriangularEast);
            if (vertical) {
                result.setWidth(qMax(result.width(), minimum));
            } else {
                result.setHeight(qMax(result.height(), minimum));
            }
        }
        return result;
    }
};

// self-test trace: appended to VrecordQt6-selftest-trace.log (a file: survives
// a hang and a GUI-subsystem exe's lost stderr); CI prints it on failure
void selfTestTrace(const QString& step) {
    if (!BackendController::testMode()) {
        return;
    }
    QFile file(QDir(Platform::stateDir(QCoreApplication::applicationDirPath())).filePath(QStringLiteral("VrecordQt6-selftest-trace.log")));
    if (file.open(QIODevice::WriteOnly | QIODevice::Append | QIODevice::Text)) {
        file.write(QStringLiteral("%1 trace %2\n").arg(QDateTime::currentDateTime().toString(Qt::ISODate), step).toUtf8());
    }
}

QPalette stockDarkPalette() {
    QPalette palette;
    palette.setColor(QPalette::Window, QColor(53, 53, 53));
    palette.setColor(QPalette::WindowText, QColor(255, 255, 255));
    palette.setColor(QPalette::Base, QColor(25, 25, 25));
    palette.setColor(QPalette::AlternateBase, QColor(64, 64, 64));
    palette.setColor(QPalette::ToolTipBase, QColor(53, 53, 53));
    palette.setColor(QPalette::ToolTipText, QColor(255, 255, 255));
    palette.setColor(QPalette::Text, QColor(245, 247, 250));
    palette.setColor(QPalette::Button, QColor(53, 53, 53));
    palette.setColor(QPalette::ButtonText, QColor(255, 255, 255));
    palette.setColor(QPalette::BrightText, QColor(255, 85, 85));
    palette.setColor(QPalette::Highlight, QColor(42, 130, 218));
    palette.setColor(QPalette::HighlightedText, QColor(255, 255, 255));
    palette.setColor(QPalette::PlaceholderText, QColor(208, 212, 217));
    palette.setColor(QPalette::Disabled, QPalette::WindowText, QColor(160, 160, 160));
    palette.setColor(QPalette::Disabled, QPalette::Text, QColor(170, 175, 181));
    palette.setColor(QPalette::Disabled, QPalette::ButtonText, QColor(160, 160, 160));
    palette.setColor(QPalette::Disabled, QPalette::Highlight, QColor(80, 80, 80));
    palette.setColor(QPalette::Disabled, QPalette::HighlightedText, QColor(255, 255, 255));
    return palette;
}

QPalette stockLightPalette() {
    QPalette palette;
    palette.setColor(QPalette::Window, QColor(239, 239, 239));
    palette.setColor(QPalette::WindowText, QColor(0, 0, 0));
    palette.setColor(QPalette::Base, QColor(255, 255, 255));
    palette.setColor(QPalette::AlternateBase, QColor(245, 245, 245));
    palette.setColor(QPalette::ToolTipBase, QColor(255, 255, 255));
    palette.setColor(QPalette::ToolTipText, QColor(0, 0, 0));
    palette.setColor(QPalette::Text, QColor(22, 24, 28));
    palette.setColor(QPalette::Button, QColor(239, 239, 239));
    palette.setColor(QPalette::ButtonText, QColor(0, 0, 0));
    palette.setColor(QPalette::BrightText, QColor(255, 85, 85));
    palette.setColor(QPalette::Highlight, QColor(42, 130, 218));
    palette.setColor(QPalette::HighlightedText, QColor(255, 255, 255));
    palette.setColor(QPalette::PlaceholderText, QColor(95, 99, 104));
    palette.setColor(QPalette::Disabled, QPalette::WindowText, QColor(120, 120, 120));
    palette.setColor(QPalette::Disabled, QPalette::Text, QColor(107, 114, 128));
    palette.setColor(QPalette::Disabled, QPalette::ButtonText, QColor(120, 120, 120));
    palette.setColor(QPalette::Disabled, QPalette::Highlight, QColor(200, 200, 200));
    palette.setColor(QPalette::Disabled, QPalette::HighlightedText, QColor(0, 0, 0));
    return palette;
}

bool systemPrefersDarkTheme() {
#if QT_VERSION >= QT_VERSION_CHECK(6, 5, 0)
    return QGuiApplication::styleHints()->colorScheme() != Qt::ColorScheme::Light;
#else
    return true;
#endif
}
}

namespace {
bool s_cliMode = false;
QString s_configPathOverride;

// audio-only mode (DEVICE_INPUT_CHOICE 2): the system API the script records
// a device through, and "Blackmagic" = the DeckLink card's own audio
const QString kAudioCard = QStringLiteral("Blackmagic");

QString audioApiName() {
#if defined(Q_OS_WIN)
    return QStringLiteral("DirectShow");
#elif defined(Q_OS_MACOS)
    return QStringLiteral("AVFoundation");
#else
    return QStringLiteral("ALSA");
#endif
}

QString audioDeviceLabel(const QString& id) {
    return id == kAudioCard ? QStringLiteral("Blackmagic (DeckLink card audio)") : id;
}

// as the script's _audio_dev_is_decklink: the card records at 48 kHz. On
// Windows another Blackmagic-named device ("Blackmagic WDM Capture", an
// Intensity's "Line In (Blackmagic ...)") is a DirectShow device
bool audioDeviceIsCard(const QString& id) {
#if defined(Q_OS_WIN)
    return id == kAudioCard;
#else
    return id.contains(kAudioCard);
#endif
}
}  // namespace

void MainWindow::setCliMode(bool enabled) {
    s_cliMode = enabled;
}

void MainWindow::setConfigPathOverride(const QString& path) {
    s_configPathOverride = path;
}

MainWindow::MainWindow(const QString& packageRoot, QWidget* parent)
    : QMainWindow(parent)
    , m_config(VrecordConfig::load(QStringLiteral("vrecord"), s_configPathOverride))
    , m_backend(packageRoot, this) {
    m_backend.setManagedOutputs(true);
    m_misrcLink = new MisrcStopLink(this);
    selfTestTrace(QStringLiteral("ctor: buildUi"));
    buildUi();
    connect(m_misrcLink, &MisrcStopLink::stateChanged, this, [this] {
        if (m_misrcLinkStatus) {
            m_misrcLinkStatus->setText(m_misrcLink->statusText());
        }
    });
    connect(m_misrcLink, &MisrcStopLink::stopReceived, this, &MainWindow::onMisrcStop);
    selfTestTrace(QStringLiteral("ctor: populateFromConfig"));
    populateFromConfig();
    applySelectedTheme();
    selfTestTrace(QStringLiteral("ctor: refreshDeckLinkDevices"));
    refreshDeckLinkDevices();
    selfTestTrace(QStringLiteral("ctor: connect signals"));
    // (the self-test runs only with --self-test: it drives every action and
    // would stop the live preview and stomp the user's fields on each launch)
    updateDerivedState();

    // frames arrive as fast as the card delivers them; each one repaints its pane
    connect(&m_backend, &BackendController::inputFrame, this, [this](const QImage& frame) {
        m_inputView->setFrame(frame);
        // relay: the card outputs exactly the input frames, so the output pane
        // shows them too (playout / the test signal take the pane over)
        if (m_backend.isPreviewRelaying() && !m_backend.isFileOutputActive() && !m_backend.isManagedTestSignalRunning()) {
            if (!m_outputMirrorsInput) {
                m_outputMirrorsInput = true;
                m_outputView->setCaption(QStringLiteral("relay: live input on the output"));
            }
            m_outputView->setFrame(frame);
        } else if (m_outputMirrorsInput) {
            m_outputMirrorsInput = false;
            if (!m_backend.isFileOutputActive() && !m_backend.isManagedTestSignalRunning()) {
                m_outputView->setCaption(QString());
                m_outputView->clearFrame(QStringLiteral("No hardware output running"));
            }
        }
    });
    connect(&m_backend, &BackendController::outputFrame, m_outputView, &VideoView::setFrame);
    connect(&m_backend, &BackendController::inputSignalPresent, this, [this](bool present) {
        // what the card says about its input, not a guess from the picture
        const QRadioButton* ajaRadio = m_inputChoiceRadios.value(QStringLiteral("4"));
        const QString where = ajaRadio && ajaRadio->isChecked()
            ? QStringLiteral("%1, %2 input").arg(m_ajaCardCombo->currentText(), m_ajaVideoInputCombo->currentText())
            : QStringLiteral("%1, %2 input").arg(m_deckLinkCombo->currentText(), m_videoInputCombo->currentText());
        m_inputSignalMissing = !present;
        if (present) {
            m_inputView->setNotice(QString());
            appendActivity(QStringLiteral("input: signal present on %1").arg(where));
            statusBar()->showMessage(QStringLiteral("Input signal present"), 5000);
        } else {
            m_inputView->setNotice(QStringLiteral("NO INPUT SIGNAL\n%1\nThe card reports nothing on this input - check the source and the cable").arg(where));
            appendActivity(QStringLiteral("input: the card reports NO SIGNAL on %1").arg(where));
            statusBar()->showMessage(QStringLiteral("No input signal on %1").arg(where), 8000);
        }
    });
    connect(&m_backend, &BackendController::vbiLinesStatus, this, [this](const QString& message) {
        appendActivity(message);
        updateDeckVbiState();   // the VBI frame's note shows the card's last report
    });
    connect(&m_backend, &BackendController::inputStatus, this, [this](const QString& message) {
        if (!message.startsWith(QStringLiteral("streaming"))) {
            m_inputView->setNotice(QString());   // a feed starting or stopping: its own message shows
        }
        if (message.startsWith(QStringLiteral("starting"))) {
            m_inputSignalMissing = false;
        }
        m_inputView->setCaption(message.startsWith(QStringLiteral("streaming")) ? message.mid(11).chopped(1) : QString());
        if (!message.startsWith(QStringLiteral("streaming"))) {
            if (!message.startsWith(QStringLiteral("starting")) && !message.contains(QStringLiteral("failed"))) {
                m_inputView->clearFrame(QStringLiteral("Input preview %1").arg(message));
                updatePreviewButton();
            } else {
                m_inputView->setMessage(QStringLiteral("Input preview %1").arg(message));
            }
        }
        appendActivity(QStringLiteral("input: %1").arg(message));
    });
    connect(&m_backend, &BackendController::outputStatus, this, [this](const QString& message) {
        if (message.startsWith(QStringLiteral("playing")) || message.startsWith(QStringLiteral("holding")) || message.startsWith(QStringLiteral("test signal"))) {
            m_outputView->setCaption(message);
        } else if (message.startsWith(QStringLiteral("stopped")) || message.startsWith(QStringLiteral("could not"))) {
            m_outputView->clearFrame(QStringLiteral("Output %1").arg(message));
        }
        appendActivity(QStringLiteral("output: %1").arg(message));
    });
    connect(&m_backend, &BackendController::inputModeDetected, this, &MainWindow::followInputMode);
    connect(&m_backend, &BackendController::inputAspectDetected, this, &MainWindow::onInputAspectDetected);
    // a UVC device on Auto size showed its raster: SD / HD is known now
    connect(&m_backend, &BackendController::uvcRasterLearned, this, [this] { updateDerivedState(); });
    connect(&m_backend, &BackendController::testSignalResult, this, [this](bool ok, const QString& message) {
        if (!ok) {
            m_testSignalOutputCheck->blockSignals(true);
            m_testSignalOutputCheck->setChecked(false);
            m_testSignalOutputCheck->blockSignals(false);
            syncConfigFromUi();
            m_outputView->clearFrame(QStringLiteral("No hardware output running"));
            showError(message);
        } else {
            statusBar()->showMessage(QStringLiteral("Test signal output running"), 3000);
        }
        updatePreviewButton();
    });
    connect(&m_backend, &BackendController::inputAudioLevels, this, [this](const QVector<float>& peak, const QVector<float>& rms) {
        m_previewMeter->setLevels(peak, rms);
        // relay: the output carries the monitored pair of the input
        if (m_backend.isPreviewRelaying() && !m_backend.isFileOutputActive() && !m_backend.isManagedTestSignalRunning()) {
            const int pair = m_monitorPairCombo->currentIndex();
            m_outputMeter->setLevels({peak.value(pair * 2, -120.0f), peak.value(pair * 2 + 1, -120.0f)},
                                     {rms.value(pair * 2, -120.0f), rms.value(pair * 2 + 1, -120.0f)});
        }
    });
    connect(&m_backend, &BackendController::outputAudioLevels, m_outputMeter, &LevelMeter::setLevels);
    connect(&m_backend, &BackendController::shellStarted, this, [this](const QString& mode) {
        if (m_backend.isSessionMonitorActive()) {
            m_inputView->clearFrame(QStringLiteral("%1 - monitoring here").arg(mode));
            m_inputView->setCaption(mode == QStringLiteral("record") ? QStringLiteral("RECORDING - press Stop Recording to finish")
                                                                     : QStringLiteral("%1 (in-pane monitor)").arg(mode));
        } else {
            m_inputView->clearFrame(mode == QStringLiteral("record")
                                        ? QStringLiteral("Recording - monitor in the player window.\nClose that window (or press Stop Recording) to finish.")
                                        : QStringLiteral("%1 running in the player window").arg(mode));
        }
        m_recordButton->setText(mode == QStringLiteral("record") ? QStringLiteral("Stop Recording") : QStringLiteral("Stop %1").arg(mode));
        if (mode == QStringLiteral("record")) {
            m_recordStartedMs = QDateTime::currentMSecsSinceEpoch();
            m_recordStopReason.clear();
            m_recordStopAnnounced = false;
        }
        // the session took the card (releaseDeckLink stopped the generator and
        // any playout): reflect that instead of leaving a stale tick behind
        if (m_testSignalOutputCheck->isChecked()) {
            m_testSignalOutputCheck->blockSignals(true);
            m_testSignalOutputCheck->setChecked(false);
            m_testSignalOutputCheck->blockSignals(false);
            syncConfigFromUi();
        }
        m_outputView->clearFrame(QStringLiteral("Output released to the %1 session").arg(mode));
        updatePreviewButton();
        updateStandardState();
        appendActivity(QStringLiteral("backend: %1 started").arg(mode));
    });
    connect(&m_backend, &BackendController::shellFinished, this, [this](const QString& mode, int exitCode, const QString& message) {
        if (m_uvcControls) {
            m_uvcControls->rearmStandardWatch();   // a switch held back during the session
        }
        m_recordButton->setText(QStringLiteral("Record"));
        updateStandardState();
        appendActivity(QStringLiteral("backend: %1 finished (exit %2)").arg(mode).arg(exitCode));
        if (mode == QStringLiteral("record")) {
            announceRecordStop(recordFinishReason(exitCode));
        }
        if (exitCode != 0) {
            showError(QStringLiteral("The %1 session ended with exit code %2.\n\n%3\n\nFull log: %4")
                          .arg(mode).arg(exitCode).arg(message, QDir::toNativeSeparators(m_backend.shellLogPath())));
        } else if (const QString warning = BackendController::sessionSignalWarning(m_backend.shellLogPath()); !warning.isEmpty()) {
            // it ran, but the card had nothing on its input
            showError(QStringLiteral("The %1 session finished, but:\n\n%2").arg(mode, warning));
        } else {
            statusBar()->showMessage(QStringLiteral("%1 finished").arg(mode), 5000);
        }
        // back to the live preview, as the window started (the command line
        // starts the preview only when told to)
        if (!s_cliMode) {
            startPreviewQuietly();
        }
    });

    // legacy parity: the live input preview starts automatically with the
    // window (not in the self-test: it drives every action itself)
    if (!BackendController::testMode() && !s_cliMode) {
        startPreviewQuietly();
        // scope pop-outs and the group window open as they were at the last close
        QTimer::singleShot(0, this, [this] { m_scopeDock->restoreSavedWindows(); });
    }
    // indicator lights: checked in the background once the window is up
    QTimer::singleShot(300, this, &MainWindow::refreshComponents);
    // update check: a few seconds after start, at most once a day (never in
    // the self-test)
    if (!BackendController::testMode() && !s_cliMode && m_updates->mode() != UpdateManager::Mode::Off && m_updates->checkDue()) {
        QTimer::singleShot(5000, this, [this] { m_updates->check(false); });
    }
    selfTestTrace(QStringLiteral("ctor: done"));
}

// ---------------------------------------------------------------- updates

QWidget* MainWindow::buildUpdatesPage(QWidget* parent) {
    m_updates = new UpdateManager(m_backend.packageRoot(), this);
    auto* page = new QWidget(parent);
    auto* layout = new QVBoxLayout(page);
    auto* form = new QFormLayout();
    auto* versionLabel = new QLabel(QStringLiteral("%1 (%2 copy, updates from github.com/%3)")
                                        .arg(UpdateManager::currentVersion(), m_updates->installKind(), UpdateManager::repository()),
                                    page);
    versionLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
    form->addRow(QStringLiteral("This version"), versionLabel);
    m_updateModeCombo = new QComboBox(page);
    m_updateModeCombo->addItem(QStringLiteral("Off"), int(UpdateManager::Mode::Off));
    m_updateModeCombo->addItem(QStringLiteral("Tell me when an update is available"), int(UpdateManager::Mode::Notify));
    m_updateModeCombo->addItem(QStringLiteral("Download automatically, install when vrecord closes"), int(UpdateManager::Mode::Auto));
    m_updateModeCombo->setCurrentIndex(m_updateModeCombo->findData(int(m_updates->mode())));
    form->addRow(QStringLiteral("Automatic updates"), m_updateModeCombo);
    layout->addLayout(form);

    auto* buttons = new QHBoxLayout();
    m_updateCheckButton = new QPushButton(QStringLiteral("Check for updates"), page);
    m_updateCheckButton->setProperty("cliAction", QStringLiteral("update-check"));
    m_updateInstallButton = new QPushButton(QStringLiteral("Install and restart"), page);
    m_updateInstallButton->setProperty("cliAction", QStringLiteral("update-install"));
    m_updateInstallButton->setEnabled(false);
    m_updateInstallButton->setToolTip(QStringLiteral("Close vrecord, install the downloaded update and start it again"));
    buttons->addWidget(m_updateCheckButton);
    buttons->addWidget(m_updateInstallButton);
    buttons->addStretch(1);
    layout->addLayout(buttons);
    m_updateProgress = new QProgressBar(page);
    m_updateProgress->setVisible(false);
    layout->addWidget(m_updateProgress);
    m_updateStatus = new QLabel(QStringLiteral("Not checked yet."), page);
    m_updateStatus->setWordWrap(true);
    m_updateStatus->setTextFormat(Qt::RichText);
    m_updateStatus->setOpenExternalLinks(true);
    layout->addWidget(m_updateStatus);
    layout->addStretch(1);

    connect(m_updateModeCombo, &QComboBox::currentIndexChanged, this, [this] {
        m_updates->setMode(UpdateManager::Mode(m_updateModeCombo->currentData().toInt()));
    });
    connect(m_updateCheckButton, &QPushButton::clicked, this, [this] {
        if (m_updates->isReady()) {
            setUpdateStatus(QStringLiteral("Update %1 is downloaded and ready to install.").arg(m_updates->pendingInfo().tag));
            return;
        }
        m_updateCheckButton->setEnabled(false);
        setUpdateStatus(QStringLiteral("Checking ..."));
        m_updateCheckUserInitiated = true;
        m_updates->check(true);
    });
    connect(m_updateInstallButton, &QPushButton::clicked, this, &MainWindow::installUpdateNow);
    connect(m_updates, &UpdateManager::checkFinished, this, &MainWindow::onUpdateCheckFinished);
    connect(m_updates, &UpdateManager::downloadProgress, this, [this](qint64 received, qint64 total) {
        m_updateProgress->setVisible(true);
        m_updateProgress->setRange(0, total > 0 ? 1000 : 0);
        if (total > 0) {
            m_updateProgress->setValue(int(received * 1000 / total));
        }
        m_updateProgress->setFormat(QStringLiteral("%1 of %2 MB").arg(received / 1048576).arg(total / 1048576));
    });
    connect(m_updates, &UpdateManager::downloadFinished, this, &MainWindow::onUpdateDownloaded);
    return page;
}

void MainWindow::setUpdateStatus(const QString& text) {
    m_updateStatus->setText(text.toHtmlEscaped());
}

void MainWindow::onUpdateCheckFinished(bool ok, bool available, const UpdateInfo& info, const QString& message) {
    const bool userInitiated = m_updateCheckUserInitiated;
    m_updateCheckUserInitiated = false;
    m_updateCheckButton->setEnabled(true);
    if (!ok || !available) {
        setUpdateStatus(message);
        if (userInitiated && !ok) {
            appendActivity(QStringLiteral("update check: %1").arg(message));
        }
        return;
    }
    appendActivity(QStringLiteral("update: %1").arg(message));
    m_updateStatus->setText(QStringLiteral("%1 <a href=\"%2\">Release notes</a>")
                                .arg(message.toHtmlEscaped(), info.pageUrl.toString(QUrl::FullyEncoded).toHtmlEscaped()));
    if (m_updates->mode() == UpdateManager::Mode::Auto) {
        startUpdateDownload(info);
        return;
    }
    statusBar()->showMessage(QStringLiteral("vrecord %1 is available - Config > Updates").arg(info.tag), 15000);
    // never interrupt a recording with a prompt: the status line says it
    if (m_backend.isShellRunning()) {
        return;
    }
    auto* box = new QMessageBox(QMessageBox::Information, QStringLiteral("vrecord update"),
                                QStringLiteral("vrecord %1 is available (this copy: %2).\n\nDownload and install it?")
                                    .arg(info.tag, UpdateManager::currentVersion()),
                                QMessageBox::NoButton, this);
    box->setAttribute(Qt::WA_DeleteOnClose);
    if (!info.notes.isEmpty()) {
        box->setDetailedText(info.notes.left(4000));
    }
    QPushButton* downloadButton = box->addButton(QStringLiteral("Download"), QMessageBox::AcceptRole);
    box->addButton(QStringLiteral("Later"), QMessageBox::RejectRole);
    QPushButton* skipButton = box->addButton(QStringLiteral("Skip this version"), QMessageBox::DestructiveRole);
    connect(box, &QMessageBox::finished, this, [this, box, downloadButton, skipButton, info] {
        if (box->clickedButton() == downloadButton) {
            startUpdateDownload(info);
        } else if (box->clickedButton() == skipButton) {
            m_updates->setSkippedTag(info.tag);
            setUpdateStatus(QStringLiteral("Update %1 skipped - Check for updates still offers it.").arg(info.tag));
        }
    });
    box->open();   // non-modal: the window keeps working
}

void MainWindow::startUpdateDownload(const UpdateInfo& info) {
    setUpdateStatus(QStringLiteral("Downloading %1 ...").arg(info.assetName));
    m_updateCheckButton->setEnabled(false);
    m_updateProgress->setVisible(true);
    m_updateProgress->setRange(0, 0);
    m_updates->download(info);
}

void MainWindow::onUpdateDownloaded(bool ok, const QString& message) {
    m_updateCheckButton->setEnabled(true);
    m_updateProgress->setVisible(false);
    appendActivity(QStringLiteral("update: %1").arg(message));
    if (!ok) {
        setUpdateStatus(message);
        return;
    }
    const QString tag = m_updates->pendingInfo().tag;
    m_updateInstallButton->setEnabled(true);
    // installs when the window closes; "Install and restart" does it now
    m_installUpdateOnExit = true;
    setUpdateStatus(QStringLiteral("Update %1 is ready. It installs when vrecord closes, or now with Install and restart.").arg(tag));
    statusBar()->showMessage(QStringLiteral("Update %1 ready - installs when vrecord closes").arg(tag), 15000);
}

void MainWindow::installUpdateNow() {
    if (!m_updates->isReady()) {
        return;
    }
    if (m_backend.isShellRunning()) {
        showError(QStringLiteral("A %1 session is running - stop it before installing the update.").arg(m_backend.shellMode()));
        return;
    }
    m_restartAfterUpdate = true;
    close();   // closeEvent cleans up and starts the installer
    m_restartAfterUpdate = false;   // still open: the close was cancelled
}

// ---------------------------------------------------------------- deck control

void MainWindow::setDeckControlEnabled(bool enabled) {
    m_deckControl->setEnabled(enabled);
    for (QPushButton* button : m_deckButtons) {
        button->setEnabled(enabled && m_deckControl->isAvailable());
    }
}

// the GTK "Scan timecode types": open the input once per timecode type and
// report what each carries (the card's input is exclusive, so the preview
// pauses meanwhile and resumes afterwards)
void MainWindow::startTimecodeScan() {
    if (m_timecodeScanProcess) {
        return;
    }
    if (m_backend.isShellRunning()) {
        showError(QStringLiteral("Stop the running session first - it is using the card."));
        return;
    }
    syncConfigFromUi();
    if (m_config.value(QStringLiteral("DECKLINK_INPUT_CHOICE")).trimmed().isEmpty()) {
        showError(QStringLiteral("Select a DeckLink device first."));
        return;
    }
    m_timecodeScanResumePreview = m_backend.isVideoPreviewActive();
    if (m_timecodeScanResumePreview) {
        m_backend.stopVideoPreview();
        m_inputView->clearFrame(QStringLiteral("Preview paused for the timecode scan"));
    }
    m_timecodeScanQueue = {QStringLiteral("all"), QStringLiteral("rp188vitc"), QStringLiteral("rp188vitc2"), QStringLiteral("rp188ltc"),
                           QStringLiteral("rp188any"), QStringLiteral("vitc"), QStringLiteral("vitc2"), QStringLiteral("serial")};
    m_timecodeScanText->setPlainText(QStringLiteral("Type          Timecode\n"));
    m_timecodeScanButton->setEnabled(false);
    m_timecodeScanButton->setText(QStringLiteral("Scanning ..."));
    runNextTimecodeScan();
}

void MainWindow::runNextTimecodeScan() {
    if (m_timecodeScanQueue.isEmpty()) {
        finishTimecodeScan();
        return;
    }
    const QString type = m_timecodeScanQueue.takeFirst();
    m_timecodeScanProcess = new QProcess(this);
    m_timecodeScanProcess->setProcessChannelMode(QProcess::MergedChannels);
    Platform::prepareChild(m_timecodeScanProcess);
    auto* timeout = new QTimer(m_timecodeScanProcess);
    timeout->setSingleShot(true);
    connect(timeout, &QTimer::timeout, m_timecodeScanProcess, &QProcess::kill);
    connect(m_timecodeScanProcess, &QProcess::finished, this, [this, type](int, QProcess::ExitStatus) {
        const QString output = QString::fromLocal8Bit(m_timecodeScanProcess->readAll());
        m_timecodeScanProcess->deleteLater();
        m_timecodeScanProcess = nullptr;
        static const QRegularExpression tc(QStringLiteral("^\\s*timecode\\s*:\\s*(\\S+)"), QRegularExpression::MultilineOption);
        const QRegularExpressionMatch match = tc.match(output);
        m_timecodeScanText->appendPlainText(QStringLiteral("%1 %2").arg(type, -13).arg(match.hasMatch() ? match.captured(1) : QStringLiteral("none")));
        runNextTimecodeScan();
    });
    const QString ffmpeg = Platform::toolPath(m_backend.packageRoot(), QStringLiteral("ffmpeg-ma"));
    m_timecodeScanProcess->start(ffmpeg, {QStringLiteral("-nostdin"), QStringLiteral("-hide_banner"), QStringLiteral("-loglevel"), QStringLiteral("info"),
                                          QStringLiteral("-timecode_format"), type,
                                          QStringLiteral("-video_input"), VrecordOptions::ffmpegVideoInput(m_config.value(QStringLiteral("VIDEO_INPUT_CHOICE"))),
                                          QStringLiteral("-f"), QStringLiteral("decklink"),
                                          QStringLiteral("-i"), m_config.value(QStringLiteral("DECKLINK_INPUT_CHOICE")).trimmed()});
    timeout->start(8000);
}

void MainWindow::finishTimecodeScan() {
    m_timecodeScanButton->setEnabled(true);
    m_timecodeScanButton->setText(QStringLiteral("Scan timecode types"));
    appendActivity(QStringLiteral("timecode scan finished"));
    if (m_timecodeScanResumePreview) {
        startPreviewQuietly();
    }
}

// ---------------------------------------------------------------- components

void MainWindow::refreshComponents() {
    if (m_componentsChecking) {
        return;
    }
    m_componentsChecking = true;
    m_componentsRecheck->setEnabled(false);
    m_componentsSummary->setText(QStringLiteral("Checking ..."));
    // each tool is started once for its version: keep that off the GUI thread
    const QString root = m_backend.packageRoot();
    QThread* worker = QThread::create([this, root] {
        const QVector<ComponentStatus> components = checkComponents(root);
        QMetaObject::invokeMethod(this, [this, components] { showComponents(components); }, Qt::QueuedConnection);
    });
    connect(worker, &QThread::finished, worker, &QObject::deleteLater);
    worker->start();
}

void MainWindow::showComponents(const QVector<ComponentStatus>& components) {
    m_componentsChecking = false;
    m_componentsRecheck->setEnabled(true);
    while (QLayoutItem* item = m_componentsGrid->takeAt(0)) {
        delete item->widget();
        delete item;
    }
    int row = 0;
    int requiredMissing = 0;
    int optionalPresent = 0;
    int optionalTotal = 0;
    bool headerOptional = false;
    const auto heading = [&](const QString& text) {
        auto* label = new QLabel(QStringLiteral("<b>%1</b>").arg(text), m_componentsPanel);
        m_componentsGrid->addWidget(label, row++, 0, 1, 3);
    };
    heading(QStringLiteral("Required"));
    for (const ComponentStatus& component : components) {
        if (!component.required && !headerOptional) {
            headerOptional = true;
            heading(QStringLiteral("Optional tools"));
        }
        // green = present, amber = present but missing a feature, red =
        // missing and required, grey = optional and not installed
        QString colour = QStringLiteral("#2ecc40");
        QString state = QStringLiteral("installed");
        if (!component.found) {
            colour = component.required ? QStringLiteral("#e74c3c") : QStringLiteral("#7f8c8d");
            state = QStringLiteral("not installed");
        } else if (component.degraded) {
            colour = QStringLiteral("#f39c12");
            state = QStringLiteral("limited");
        }
        if (component.required && !component.found) {
            ++requiredMissing;
        }
        if (!component.required) {
            ++optionalTotal;
            optionalPresent += component.found ? 1 : 0;
        }
        auto* light = new QLabel(m_componentsPanel);
        light->setFixedSize(12, 12);
        light->setStyleSheet(QStringLiteral("background:%1; border-radius:6px; border:1px solid #222;").arg(colour));
        auto* name = new QLabel(component.name, m_componentsPanel);
        auto* info = new QLabel(component.found ? (component.version.isEmpty() ? state : component.version) : component.detail, m_componentsPanel);
        info->setStyleSheet(QStringLiteral("color: palette(mid);"));
        QStringList tip{QStringLiteral("%1 - %2").arg(component.name, state), QStringLiteral("Used for: %1").arg(component.purpose)};
        if (!component.path.isEmpty()) {
            tip << QStringLiteral("Location: %1").arg(component.path);
        }
        if (!component.version.isEmpty()) {
            tip << QStringLiteral("Version: %1").arg(component.version);
        }
        if (!component.detail.isEmpty()) {
            tip << component.detail;
        }
        for (QLabel* label : {light, name, info}) {
            label->setToolTip(tip.join(QLatin1Char('\n')));
        }
        m_componentsGrid->addWidget(light, row, 0, Qt::AlignVCenter);
        m_componentsGrid->addWidget(name, row, 1);
        m_componentsGrid->addWidget(info, row, 2);
        ++row;
    }
    m_componentsGrid->setColumnStretch(2, 1);
    for (const ComponentStatus& component : components) {
        if (component.name == QStringLiteral("dvpackager") && m_dvPackagerBox) {
            m_dvPackagerBox->setEnabled(component.found);
            m_dvPackagerBox->setToolTip(component.found
                                            ? QStringLiteral("dvpackager splits / rewraps the DV capture afterwards (%1)").arg(component.path)
                                            : QStringLiteral("dvpackager is not installed - DV is saved as captured."));
        }
    }
    m_componentsSummary->setText(requiredMissing == 0
                                     ? QStringLiteral("All required parts present - %1 of %2 optional tools").arg(optionalPresent).arg(optionalTotal)
                                     : QStringLiteral("%1 required part(s) missing").arg(requiredMissing));
    // the FFmpeg Status box: what the backend's ffmpeg-ma can do
    QStringList status;
    for (const ComponentStatus& component : components) {
        if (component.name.startsWith(QStringLiteral("ffmpeg-ma")) || component.name.startsWith(QStringLiteral("ffplay-ma"))
            || component.name.startsWith(QStringLiteral("ffprobe-ma"))) {
            status << QStringLiteral("%1: %2").arg(component.name, component.found ? component.version : QStringLiteral("missing"));
            if (!component.detail.isEmpty()) {
                status << QStringLiteral("  %1").arg(component.detail);
            }
            if (!component.path.isEmpty()) {
                status << QStringLiteral("  %1").arg(component.path);
            }
        }
    }
    m_ffmpegStatusText->setPlainText(status.join(QLatin1Char('\n')));
}

bool MainWindow::selectTab(const QString& title) {
    for (int i = 0; i < m_tabs->count(); ++i) {
        if (m_tabs->tabText(i).compare(title, Qt::CaseInsensitive) == 0) {
            m_tabs->setCurrentIndex(i);
            return true;
        }
    }
    return false;
}

void MainWindow::startPreviewQuietly() {
    syncConfigFromUi();
    QString previewError;
    if (!m_backend.startVideoPreview(m_config, &previewError)) {
        m_inputView->clearFrame(QStringLiteral("Live preview not running: %1").arg(previewError));
    }
    updatePreviewButton();
}

void MainWindow::updatePreviewButton() {
    const bool active = m_backend.isVideoPreviewActive();
    m_previewToggleButton->setText(active ? QStringLiteral("Stop Preview") : QStringLiteral("Start Preview"));
    m_previewToggleButton->setIcon(builtinIcon(active ? QStyle::SP_MediaStop : QStyle::SP_MediaPlay));
    m_previewToggleButton->setEnabled(!m_backend.isShellRunning());
}

void MainWindow::appendActivity(const QString& line) {
    if (s_cliMode && m_cli.verbose) {
        fprintf(stdout, "  | %s\n", qPrintable(line));
        fflush(stdout);
    }
    if (m_activityText) {
        m_activityText->appendPlainText(QStringLiteral("%1  %2").arg(QTime::currentTime().toString(QStringLiteral("HH:mm:ss")), line));
    }
}
namespace {
// the page a tab shows: the constructor puts every page in a scroll area
// (QTabWidget::widget() is that area), so a page compares by this
QWidget* tabPage(const QTabWidget* tabs, int index) {
    QWidget* widget = tabs->widget(index);
    auto* scroll = qobject_cast<QScrollArea*>(widget);
    return scroll && scroll->widget() ? scroll->widget() : widget;
}

// "PCM (uncompressed)" etc.; the item data keeps the shell's spelling
void labelAudioCodecItems(QComboBox* combo) {
    for (int i = 0; i < combo->count(); ++i) {
        const QString value = combo->itemText(i);
        combo->setItemData(i, value);
        combo->setItemText(i, VrecordOptions::audioCodecLabel(value));
    }
}

void setComboItemEnabled(QComboBox* combo, int index, bool enabled) {
    if (auto* model = qobject_cast<QStandardItemModel*>(combo->model())) {
        if (QStandardItem* item = model->item(index)) {
            item->setEnabled(enabled);
        }
    }
}
} // namespace

QComboBox* MainWindow::makeCombo(const QStringList& items) {
    auto* combo = new QComboBox(this);
    combo->addItems(items);
    return combo;
}

// show "MOV (QuickTime)" etc.; the item data keeps the shell's spelling
void MainWindow::labelContainerItems(QComboBox* combo) {
    for (int i = 0; i < combo->count(); ++i) {
        const QString value = combo->itemText(i);
        combo->setItemData(i, value);
        combo->setItemText(i, VrecordOptions::containerLabel(value));
    }
}

QString MainWindow::choiceValue(const QComboBox* combo) {
    const QVariant data = combo->currentData();
    return data.isValid() && !data.toString().isEmpty() ? data.toString() : combo->currentText();
}

void MainWindow::registerDropTarget(QWidget* widget, QLineEdit* target, bool wantsFolder) {
    widget->setAcceptDrops(true);
    widget->installEventFilter(this);
    m_dropTargets.insert(widget, {target, wantsFolder});
}

// the local path a drop would set, or empty when the drop does not fit
QString MainWindow::dropPathFor(QObject* watched, const QMimeData* mime) const {
    const auto it = m_dropTargets.constFind(watched);
    if (it == m_dropTargets.constEnd() || !mime || !mime->hasUrls() || mime->urls().isEmpty()) {
        return {};
    }
    const QString local = mime->urls().constFirst().toLocalFile();
    if (local.isEmpty()) {
        return {};
    }
    const QFileInfo info(local);
    if (!it->target) {   // the window at large: any existing folder or file
        return info.exists() ? info.absoluteFilePath() : QString();
    }
    if (it->wantsFolder) {
        return info.isDir() ? info.absoluteFilePath() : info.absolutePath();
    }
    return info.isFile() ? info.absoluteFilePath() : QString();
}

bool MainWindow::eventFilter(QObject* watched, QEvent* event) {
    if (watched == m_barLabel && m_barLabel && event->type() == QEvent::Resize) {
        updateBarLabel();
    }
    if (watched == m_timecodeEdit && m_timecodeEdit) {
        if (event->type() == QEvent::Wheel) {
            auto* wheel = static_cast<QWheelEvent*>(event);
            const int dy = wheel->angleDelta().y();
            if (dy != 0 && m_timecodeEdit->isEnabled()) {
                if (!m_timecodeEdit->hasFocus()) {
                    // step the part under the pointer
                    m_timecodeEdit->setFocus(Qt::MouseFocusReason);
                    m_timecodeEdit->setCursorPosition(m_timecodeEdit->cursorPositionAt(wheel->position().toPoint()));
                }
                const int multiplier = (wheel->modifiers() & Qt::ShiftModifier) ? 10 : 1;
                stepTimecodeEdit((dy > 0 ? 1 : -1) * multiplier);
            }
            return true;
        }
        if (event->type() == QEvent::KeyPress) {
            auto* key = static_cast<QKeyEvent*>(event);
            const int multiplier = (key->modifiers() & Qt::ShiftModifier) ? 10 : 1;
            if (key->key() == Qt::Key_Up || key->key() == Qt::Key_Down) {
                stepTimecodeEdit((key->key() == Qt::Key_Up ? 1 : -1) * multiplier);
                return true;
            }
            if (key->key() == Qt::Key_Escape) {
                m_timecodeSeekTimer->stop();
                m_timecodeEdit->clearFocus();
                updateTransportUi();   // back to the live readout
                return true;
            }
        }
        if (event->type() == QEvent::FocusOut && m_timecodeSeekTimer->isActive()) {
            m_timecodeSeekTimer->stop();
            seekToTimecodeEdit();   // apply a pending edit when leaving the field
        }
    }
    if (m_dropTargets.contains(watched)) {
        if (event->type() == QEvent::DragEnter || event->type() == QEvent::DragMove) {
            auto* drag = static_cast<QDropEvent*>(event);
            if (!dropPathFor(watched, drag->mimeData()).isEmpty()) {
                drag->acceptProposedAction();
                return true;
            }
            if (m_dropTargets.value(watched).target) {
                // a specific box that does not take this (e.g. a folder on the
                // playout file): refuse it here rather than letting it bubble
                // up to the window-wide fallback (Qt keeps propagating drag
                // events that are not accepted, so accept with no action =
                // the "no drop" cursor, stopped here)
                drag->setDropAction(Qt::IgnoreAction);
                drag->accept();
                return true;
            }
        } else if (event->type() == QEvent::Drop) {
            auto* drop = static_cast<QDropEvent*>(event);
            const QString path = dropPathFor(watched, drop->mimeData());
            if (path.isEmpty() && m_dropTargets.value(watched).target) {
                drop->setDropAction(Qt::IgnoreAction);
                drop->accept();
                return true;
            }
            if (!path.isEmpty()) {
                QLineEdit* target = m_dropTargets.value(watched).target;
                if (!target) {   // window fallback: folder -> recording dir, file -> playout file
                    target = QFileInfo(path).isDir() ? m_dirEdit : m_playFileEdit;
                }
                target->setText(QDir::toNativeSeparators(path));
                drop->acceptProposedAction();
                statusBar()->showMessage(QStringLiteral("Set from drop: %1").arg(QDir::toNativeSeparators(path)), 4000);
                if (target == m_playFileEdit) {
                    appendActivity(QStringLiteral("playout file set by drop: %1 - press Play File to Output").arg(QFileInfo(path).fileName()));
                }
                return true;
            }
        }
    }
    return QMainWindow::eventFilter(watched, event);
}

QCheckBox* MainWindow::makeCheckBox(const QString& label) {
    return new QCheckBox(label, this);
}

QLineEdit* MainWindow::makeLineEdit() {
    return new QLineEdit(this);
}

void MainWindow::buildUi() {
    const auto styleIcon = [](QStyle::StandardPixmap pixmap) {
        return builtinIcon(pixmap);
    };
    const auto logoIcon = [this](const QString& fileName) {
        return QIcon(QDir(m_backend.packageRoot()).filePath(QStringLiteral("Resources/%1").arg(fileName)));
    };

    auto* central = new QWidget(this);
    auto* root = new QVBoxLayout(central);

    m_tabs = new QTabWidget(central);

    m_deckLinkCombo = new QComboBox(this);
    // every *_CHOICE combo offers exactly the shell backend's option values
    // (VrecordOptions.h): anything else makes `vrecord -r` abort in
    // _review_option before the capture starts
    m_videoInputCombo = makeCombo(VrecordOptions::videoInputs());
    m_audioInputCombo = makeCombo(VrecordOptions::audioInputs());
    m_audioMappingCombo = makeCombo(VrecordOptions::channelMappings());
    m_standardCombo = makeCombo(QStringList{QStringLiteral("Auto")} + VrecordOptions::standards());
    m_standardCombo->setToolTip(QStringLiteral("Auto: the Standard follows the mode the card locks on the input, and the preview switches with it.\n"
                                               "It is held for the length of a recording, Passthrough or Audio Check.\n"
                                               "A standard picked here is captured as it is, whatever the input sends.\n"
                                               "Only the modes the card can capture are listed."));
    m_videoOutputConnectionCombo = makeCombo({QStringLiteral("Auto"),
                                              QStringLiteral("SDI"),
                                              QStringLiteral("HDMI"),
                                              QStringLiteral("Component"),
                                              QStringLiteral("Composite"),
                                              QStringLiteral("S-Video")});
    m_videoOutputConnectionCombo->setToolTip(QStringLiteral("Where the test signal and file playout go out.\n"
                                                            "Auto: the connectors follow the output standard - NTSC / PAL on Composite and\n"
                                                            "S-Video, HD on Component; HDMI / SDI stay on. A connector picked here is used\n"
                                                            "as it is (Composite and S-Video cannot carry HD)."));
    m_bitDepthCombo = makeCombo(VrecordOptions::bitDepths());
    m_aspectRatioCombo = makeCombo(VrecordOptions::aspectRatios());
    m_standardStateLabel = new QLabel(this);
    m_standardStateLabel->setWordWrap(true);
    m_enforceAspectCheck = makeCheckBox(QStringLiteral("Enforce manual selection"));
    m_enforceAspectCheck->setToolTip(QStringLiteral("Unticked: the aspect ratio follows the input - 16/9 for HD and larger, and for PAL\n"
                                                    "the widescreen signalling (WSS) on line 23 when the source sends it.\n"
                                                    "Ticked: always use the aspect ratio chosen here."));
    m_embedLogsCombo = makeCombo(VrecordOptions::embedLogs());
    m_containerCombo = makeCombo(VrecordOptions::containers());
    labelContainerItems(m_containerCombo);
    m_videoCodecCombo = makeCombo(VrecordOptions::videoCodecs());
    m_audioCodecCombo = makeCombo(VrecordOptions::audioCodecs());
    labelAudioCodecItems(m_audioCodecCombo);
    m_videoCodecCombo->setToolTip(QStringLiteral("MP4 cannot hold Uncompressed, ProRes or HuffYUV video; MXF cannot hold Uncompressed or HuffYUV."));
    m_ffv1SlicesCombo = makeCombo(VrecordOptions::ffv1Slices());
    m_ffv1SlicesCombo->setToolTip(QStringLiteral("FFV1 slices per frame. Each slice is coded on its own, so the count sets how many\n"
                                                 "CPU threads one frame can be spread over, when recording and when decoding later.\n"
                                                 "Fewer slices: fewer threads and a little smaller files. More: more threads.\n"
                                                 "Auto: by picture size - 24 SD, 64 720-line, 128 1080-line, 512 UHD."));
    m_audioCodecCombo->setToolTip(QStringLiteral("Opus can only be recorded to MKV or MP4. FLAC cannot go in MOV or MXF, AAC not in MXF."));
    m_audioBitDepthCombo = makeCombo(VrecordOptions::audioBitDepths());
    m_audioBitDepthCombo->setToolTip(QStringLiteral("Bit depth of PCM and FLAC audio (AAC and Opus are lossy and have none)"));
    m_playbackViewCombo = makeCombo(VrecordOptions::playbackViews());
    m_playbackPassCombo = makeCombo(VrecordOptions::playbackViews());
    m_mp4Check = makeCheckBox(QStringLiteral("Access MP4"));
    m_frameMd5Check = makeCheckBox(QStringLiteral("FrameMD5s"));
    m_timecodeVttCheck = makeCheckBox(QStringLiteral("Timecode VTT"));
    m_qcToolsCheck = makeCheckBox(QStringLiteral("Vrecord QCTools Report"));

    // audio (GTK has these on its main page too): monitoring, the capture
    // channel count, the DeckLink capture rate, and live level meters
    m_monitorAudioCombo = makeCombo(VrecordOptions::monitorAudio());
    m_captureChannelsCombo = makeCombo(VrecordOptions::captureChannels());
    m_captureChannelsCombo->setToolTip(QStringLiteral("Audio channels captured from the card (the channel mapping picks the tracks).\n"
                                                      "2: channels 1-2 only. 4: channels 1-4 (the card captures 8). 8 / 16: all embedded channels."));
    m_ffplayMonitorCheck = makeCheckBox(QStringLiteral("ffplay monitor window (scopes / views)"));
    m_ffplayAspectCombo = makeCombo({QStringLiteral("16:9"), QStringLiteral("21:9"), QStringLiteral("5:4")});
    m_ffplayAspectCombo->setToolTip(QStringLiteral("Shape of the ffplay monitor view, to match the monitor it is shown on:\n"
                                                   "the window opens in this shape and fullscreen (f / double-click) fills that screen.\n"
                                                   "In the window, w cycles through the views."));
    m_ffplayMonitorCheck->setToolTip(QStringLiteral("Ticked: Record and Passthrough open the ffplay monitor with the selected view.\n"
                                                    "Unticked: they show in the Video Preview pane instead (no ffplay window)."));
    m_previewMeter = new LevelMeter(this);

    auto* deckTab = new QWidget(this);
    auto* deckRoot = new QVBoxLayout(deckTab);
    auto* deckInputBox = new QGroupBox(QStringLiteral("Decklink Control Options"), deckTab);
    auto* deckInputLayout = new QGridLayout(deckInputBox);
    deckInputLayout->addWidget(new QLabel(QStringLiteral("Video Card"), deckInputBox), 0, 0);
    deckInputLayout->addWidget(m_deckLinkCombo, 1, 0);
    deckInputLayout->addWidget(new QLabel(QStringLiteral("Video Input"), deckInputBox), 0, 1);
    deckInputLayout->addWidget(m_videoInputCombo, 1, 1);
    deckInputLayout->addWidget(new QLabel(QStringLiteral("Video Output"), deckInputBox), 0, 2);
    deckInputLayout->addWidget(m_videoOutputConnectionCombo, 1, 2);
    deckInputLayout->addWidget(new QLabel(QStringLiteral("Audio Input"), deckInputBox), 0, 3);
    deckInputLayout->addWidget(m_audioInputCombo, 1, 3);
    deckInputLayout->addWidget(new QLabel(QStringLiteral("Audio Channel Mapping"), deckInputBox), 2, 0);
    deckInputLayout->addWidget(m_audioMappingCombo, 3, 0);
    deckInputLayout->addWidget(new QLabel(QStringLiteral("Standard"), deckInputBox), 2, 1);
    deckInputLayout->addWidget(m_standardCombo, 3, 1);
    deckInputLayout->addWidget(new QLabel(QStringLiteral("Video Bit Depth"), deckInputBox), 2, 2);
    deckInputLayout->addWidget(m_bitDepthCombo, 3, 2);
    deckInputLayout->addWidget(new QLabel(QStringLiteral("Display Aspect Ratio"), deckInputBox), 2, 3);
    deckInputLayout->addWidget(m_aspectRatioCombo, 3, 3);
    deckInputLayout->addWidget(m_standardStateLabel, 4, 1);
    deckInputLayout->addWidget(m_enforceAspectCheck, 4, 3);

    auto* deckOutputBox = new QGroupBox(QStringLiteral("Output file options"), deckTab);
    auto* deckOutputLayout = new QGridLayout(deckOutputBox);
    deckOutputLayout->addWidget(new QLabel(QStringLiteral("Embed digitization logs"), deckOutputBox), 0, 0);
    deckOutputLayout->addWidget(m_embedLogsCombo, 1, 0);
    deckOutputLayout->addWidget(new QLabel(QStringLiteral("Select File Format"), deckOutputBox), 0, 1);
    deckOutputLayout->addWidget(m_containerCombo, 1, 1);
    deckOutputLayout->addWidget(new QLabel(QStringLiteral("Select Video Codec"), deckOutputBox), 0, 2);
    deckOutputLayout->addWidget(m_videoCodecCombo, 1, 2);
    deckOutputLayout->addWidget(new QLabel(QStringLiteral("FFV1 Slices"), deckOutputBox), 0, 3);
    deckOutputLayout->addWidget(m_ffv1SlicesCombo, 1, 3);
    deckOutputLayout->addWidget(new QLabel(QStringLiteral("Select Audio Codec"), deckOutputBox), 0, 4);
    deckOutputLayout->addWidget(m_audioCodecCombo, 1, 4);
    deckOutputLayout->addWidget(new QLabel(QStringLiteral("Audio Bit Depth"), deckOutputBox), 0, 5);
    deckOutputLayout->addWidget(m_audioBitDepthCombo, 1, 5);

    auto* deckLowerRow = new QHBoxLayout();
    auto* playbackBox = new QGroupBox(QStringLiteral("Playback options"), deckTab);
    auto* playbackLayout = new QFormLayout(playbackBox);
    playbackLayout->addRow(m_ffplayMonitorCheck);
    playbackLayout->addRow(QStringLiteral("View shape (monitor)"), m_ffplayAspectCombo);
    playbackLayout->addRow(QStringLiteral("View (recording)"), m_playbackViewCombo);
    playbackLayout->addRow(QStringLiteral("View (passthrough)"), m_playbackPassCombo);
    auto* sidecarBox = new QGroupBox(QStringLiteral("Sidecar file options"), deckTab);
    auto* sidecarLayout = new QVBoxLayout(sidecarBox);
    sidecarLayout->addWidget(m_mp4Check);
    sidecarLayout->addWidget(m_frameMd5Check);
    sidecarLayout->addWidget(m_timecodeVttCheck);
    sidecarLayout->addWidget(m_qcToolsCheck);
    auto* rs422Box = new QGroupBox(QStringLiteral("RS422 deck control and timecode"), deckTab);
    // RS-422 deck control (packaged deckcontrol) + timecode scan, as in GTK:
    // [Deck Control] + icon-only transport on one row, the readouts under it,
    // then the scan button and its results
    m_deckControl = new DeckControl(m_backend.packageRoot(), this);
    auto* rs422Layout = new QVBoxLayout(rs422Box);
    m_deckControlToggle = makeCheckBox(QStringLiteral("Deck Control"));
    m_deckControlToggle->setToolTip(m_deckControl->isAvailable()
                                        ? QStringLiteral("Control a video deck over RS-422 through the Blackmagic card (deckcontrol).\n"
                                                         "Polls the deck state and timecode twice a second while on.")
                                        : QStringLiteral("deckcontrol is not installed in the package bin folder."));
    m_deckControlToggle->setEnabled(m_deckControl->isAvailable());
    auto* deckButtonRow = new QHBoxLayout();
    deckButtonRow->setSpacing(4);
    deckButtonRow->addWidget(m_deckControlToggle);
    deckButtonRow->addSpacing(8);
    const QList<QPair<QString, QPair<QStyle::StandardPixmap, QString>>> deckVerbs{
        {QStringLiteral("rewind"), {QStyle::SP_MediaSeekBackward, QStringLiteral("Rewind")}},
        {QStringLiteral("stepback"), {QStyle::SP_ArrowLeft, QStringLiteral("Step back")}},
        {QStringLiteral("play"), {QStyle::SP_MediaPlay, QStringLiteral("Play")}},
        {QStringLiteral("stop"), {QStyle::SP_MediaStop, QStringLiteral("Stop")}},
        {QStringLiteral("stepforward"), {QStyle::SP_ArrowRight, QStringLiteral("Step forward")}},
        {QStringLiteral("fastforward"), {QStyle::SP_MediaSeekForward, QStringLiteral("Fast forward")}},
        {QStringLiteral("eject"), {QStyle::SP_CustomBase, QStringLiteral("Eject")}},
    };
    for (const auto& verb : deckVerbs) {
        // icon only (the name is the tooltip), the size of the playout transport
        const QIcon icon = styleIcon(verb.second.first);   // eject: SP_CustomBase, drawn by transportIcon
        auto* button = new QPushButton(icon, QString(), rs422Box);
        button->setIconSize(QSize(24, 24));
        button->setFixedSize(40, 30);
        button->setToolTip(QStringLiteral("Deck: %1").arg(verb.second.second));
        button->setAccessibleName(verb.second.second);
        button->setEnabled(false);
        button->setProperty("deckVerb", verb.first);
        button->setProperty("cliAction", QStringLiteral("deck"));
        connect(button, &QPushButton::clicked, this, [this, button] {
            m_deckControl->command(button->property("deckVerb").toString());
        });
        m_deckButtons << button;
        deckButtonRow->addWidget(button);
    }
    deckButtonRow->addStretch(1);
    rs422Layout->addLayout(deckButtonRow);
    auto* deckReadout = new QFormLayout();
    m_deckStateLabel = new QLabel(m_deckControl->isAvailable() ? QStringLiteral("disabled") : QStringLiteral("deckcontrol not installed"), rs422Box);
    m_deckStateLabel->setWordWrap(true);
    // the deck timecode in the same readout as the output counter: a sunken
    // base-coloured panel, the counter's monospace face and size (set once
    // the counter font is sized, below), the transport button height
    auto* deckTimecodePanel = new QFrame(rs422Box);
    deckTimecodePanel->setFrameShape(QFrame::StyledPanel);
    deckTimecodePanel->setFrameShadow(QFrame::Sunken);
    deckTimecodePanel->setBackgroundRole(QPalette::Base);
    deckTimecodePanel->setAutoFillBackground(true);
    m_deckTimecodeLabel = new QLabel(QStringLiteral("--:--:--:--"), deckTimecodePanel);
    m_deckTimecodeLabel->setAlignment(Qt::AlignCenter);
    {
        auto* panelLayout = new QHBoxLayout(deckTimecodePanel);
        panelLayout->setContentsMargins(3, 0, 3, 0);
        panelLayout->addWidget(m_deckTimecodeLabel);
    }
    auto* deckTimecodeRow = new QHBoxLayout();
    deckTimecodeRow->addWidget(deckTimecodePanel);
    deckTimecodeRow->addStretch(1);
    deckReadout->addRow(QStringLiteral("Status"), m_deckStateLabel);
    deckReadout->addRow(QStringLiteral("Timecode"), deckTimecodeRow);
    rs422Layout->addLayout(deckReadout);
    auto* scanRow = new QHBoxLayout();
    m_timecodeScanButton = new QPushButton(QStringLiteral("Scan timecode types"), rs422Box);
    m_timecodeScanButton->setProperty("cliAction", QStringLiteral("timecode-scan"));
    m_timecodeScanButton->setToolTip(QStringLiteral("Read the input once with each timecode type (RP188, VITC, serial ...) and list what it carries.\n"
                                                    "The live preview pauses during the scan."));
    m_timecodeScanButton->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    scanRow->addWidget(m_timecodeScanButton);
    scanRow->addStretch(1);
    rs422Layout->addLayout(scanRow);
    m_timecodeScanText = new QPlainTextEdit(rs422Box);
    m_timecodeScanText->setReadOnly(true);
    m_timecodeScanText->setMaximumHeight(90);
    m_timecodeScanText->setPlaceholderText(QStringLiteral("Timecode scan results"));
    rs422Layout->addWidget(m_timecodeScanText);
    connect(m_deckControlToggle, &QCheckBox::toggled, this, &MainWindow::setDeckControlEnabled);
    connect(m_deckControl, &DeckControl::stateChanged, m_deckStateLabel, &QLabel::setText);
    connect(m_deckControl, &DeckControl::timecodeChanged, m_deckTimecodeLabel, &QLabel::setText);
    connect(m_deckControl, &DeckControl::commandFinished, this, [this](const QString& verb, const QString& message) {
        statusBar()->showMessage(QStringLiteral("Deck %1: %2").arg(verb, message), 4000);
        appendActivity(QStringLiteral("deck control: %1 - %2").arg(verb, message));
    });
    connect(m_timecodeScanButton, &QPushButton::clicked, this, &MainWindow::startTimecodeScan);
    deckLowerRow->addWidget(playbackBox);
    deckLowerRow->addWidget(sidecarBox);
    deckLowerRow->addWidget(rs422Box);
    auto* deckAudioBox = new QGroupBox(QStringLiteral("Audio"), deckTab);
    auto* deckAudioLayout = new QGridLayout(deckAudioBox);
    deckAudioLayout->addWidget(new QLabel(QStringLiteral("Monitor Audio?"), deckAudioBox), 0, 0);
    deckAudioLayout->addWidget(m_monitorAudioCombo, 1, 0);
    deckAudioLayout->addWidget(new QLabel(QStringLiteral("Capture channels"), deckAudioBox), 0, 1);
    deckAudioLayout->addWidget(m_captureChannelsCombo, 1, 1);
    deckAudioLayout->addWidget(new QLabel(QStringLiteral("Sample rate"), deckAudioBox), 0, 2);
    auto* rateLabel = new QLabel(QStringLiteral("48 kHz, 24-bit in a 32-bit word (DeckLink capture)"), deckAudioBox);
    rateLabel->setToolTip(QStringLiteral("DeckLink cards capture embedded and analog audio at 48 kHz only"));
    deckAudioLayout->addWidget(rateLabel, 1, 2);
    deckAudioLayout->addWidget(new QLabel(QStringLiteral("Level meters and the monitored pair are on the Video Preview tab."), deckAudioBox), 2, 0, 1, 3);
    // VBI lines carried into the picture: the DeckLink SDK's VANC source
    // line mapping (up to three lines, 1-30), on the cards that answer for
    // it (an SDI-only DeckLink SDI 4K answers as well: what it does there is
    // not tested yet). Held on the card while the preview or a session runs
    // (BackendController::holdVbiLines). Below them the VBI frame: every VBI
    // line the card gives, above the SD picture (ffmpeg-ma's vbi_frame,
    // vrecord patch 0104)
    auto* deckVbiBox = new QGroupBox(QStringLiteral("VBI lines"), deckTab);
    auto* deckVbiLayout = new QGridLayout(deckVbiBox);
    QStringList vbiLineItems{QStringLiteral("Off")};
    for (int line = 1; line <= 30; ++line) {
        vbiLineItems << QString::number(line);
    }
    for (int i = 0; i < 3; ++i) {
        QComboBox* combo = makeCombo(vbiLineItems);
        combo->setToolTip(QStringLiteral("A VBI line (1-30) the card carries into the captured picture (the DeckLink SDK's VANC source\n"
                                         "line mapping) - for example 21 for NTSC closed captions, 22 / 23 for PAL WSS or teletext.\n"
                                         "Off: none. Up to three lines. Which inputs a card does this on depends on the model."));
        deckVbiLayout->addWidget(new QLabel(QStringLiteral("Line %1").arg(QChar(QLatin1Char('A').unicode() + i)), deckVbiBox), 0, i);
        deckVbiLayout->addWidget(combo, 1, i);
        m_deckVbiLineCombos << combo;
    }
    m_deckVbiNote = new QLabel(deckVbiBox);
    m_deckVbiNote->setWordWrap(true);
    deckVbiLayout->addWidget(m_deckVbiNote, 2, 0, 1, 3);
    m_deckVbiFrameCheck = makeCheckBox(QStringLiteral("Record every VBI line above the picture (NTSC and PAL: 720x512 / 720x608)"));
    m_deckVbiFrameCheck->setToolTip(QStringLiteral("On: NTSC and PAL captures carry every VBI line the card gives above the picture, at the D-10 / IMX\n"
                                                   "archive sizes: 720x608 for PAL (32 rows: lines 7-22 and 320-335) and 720x512 for NTSC (26 rows:\n"
                                                   "lines 8-20 and 270-282, above the whole 486-line picture). A line the card does not give stays\n"
                                                   "black, and the ingest log says which lines it gave. The DeckLink SDK documents ancillary capture\n"
                                                   "for SDI inputs; what a card gives on its other inputs depends on the model. HD is captured as before."));
    m_deckVbiPreviewCheck = makeCheckBox(QStringLiteral("Show the VBI lines in the preview"));
    m_deckVbiPreviewCheck->setToolTip(QStringLiteral("On: the preview shows the whole frame, the VBI rows above the picture. Off: the picture only.\n"
                                                     "The recording keeps them either way; the relay takes the picture only. The scopes read\n"
                                                     "what the preview shows (the vectorscope's and the RGB parade's Active area leave the VBI rows out)."));
    m_deckVbiAccessCropCheck = makeCheckBox(QStringLiteral("Leave the VBI lines out of the access MP4"));
    m_deckVbiAccessCropCheck->setToolTip(QStringLiteral("On: the access MP4 holds the picture only (720x576 PAL / 720x480 NTSC), for viewing.\n"
                                                        "Off: the whole frame, VBI rows included. The preservation file keeps them either way."));
    m_deckVbiFrameNote = new QLabel(deckVbiBox);
    m_deckVbiFrameNote->setWordWrap(true);
    deckVbiLayout->addWidget(m_deckVbiFrameCheck, 3, 0, 1, 3);
    deckVbiLayout->addWidget(m_deckVbiPreviewCheck, 4, 0, 1, 3);
    deckVbiLayout->addWidget(m_deckVbiAccessCropCheck, 5, 0, 1, 3);
    deckVbiLayout->addWidget(m_deckVbiFrameNote, 6, 0, 1, 3);
    deckRoot->addWidget(deckInputBox);
    deckRoot->addWidget(deckOutputBox);
    deckRoot->addWidget(deckAudioBox);
    deckRoot->addWidget(deckVbiBox);
    deckRoot->addLayout(deckLowerRow);
    deckRoot->addStretch();
    m_tabs->addTab(deckTab, QStringLiteral("Decklink"));

    m_dvDeviceCombo = makeCombo({QStringLiteral("auto"), QStringLiteral("device 0")});
    m_dvContainerCombo = makeCombo(VrecordOptions::dvContainers());
    labelContainerItems(m_dvContainerCombo);
    m_dvOptionSCheck = makeCheckBox(QStringLiteral("recording start flags"));
    m_dvOptionDCheck = makeCheckBox(QStringLiteral("recording timestamps jumps"));
    m_dvOptionTCheck = makeCheckBox(QStringLiteral("timecode jumps"));
    m_dvOptionTcCheck = makeCheckBox(QStringLiteral("Embed captions as subtitles"));
    auto* dvTab = new QWidget(this);
    auto* dvRoot = new QVBoxLayout(dvTab);
    auto* dvInputBox = new QGroupBox(QStringLiteral("DVRescue input options"), dvTab);
    auto* dvInputLayout = new QHBoxLayout(dvInputBox);
    auto* dvDeviceForm = new QFormLayout();
    dvDeviceForm->addRow(QStringLiteral("Select a DV Device"), m_dvDeviceCombo);
    auto* dvPackagerBox = new QGroupBox(QStringLiteral("dvpackager options"), dvInputBox);
    m_dvPackagerBox = dvPackagerBox;   // enabled by the component check
    auto* dvPackagerLayout = new QVBoxLayout(dvPackagerBox);
    dvPackagerLayout->addWidget(new QLabel(QStringLiteral("Split the output on:"), dvPackagerBox));
    dvPackagerLayout->addWidget(m_dvOptionSCheck);
    dvPackagerLayout->addWidget(m_dvOptionDCheck);
    dvPackagerLayout->addWidget(m_dvOptionTCheck);
    dvPackagerLayout->addSpacing(8);
    dvPackagerLayout->addWidget(new QLabel(QStringLiteral("Other options:"), dvPackagerBox));
    dvPackagerLayout->addWidget(m_dvOptionTcCheck);
    dvPackagerLayout->addWidget(new QLabel(QStringLiteral("Select File Format"), dvPackagerBox));
    dvPackagerLayout->addWidget(m_dvContainerCombo);
    dvInputLayout->addLayout(dvDeviceForm, 1);
    dvInputLayout->addWidget(dvPackagerBox, 1);
    auto* dvControlBox = new QGroupBox(QStringLiteral("DV deck control"), dvTab);
    auto* dvControlLayout = new QVBoxLayout(dvControlBox);
    dvControlLayout->addWidget(new QLabel(QStringLiteral("DV deck control remains backend-managed on Windows; use Record / Passthrough for transport actions."), dvControlBox));
    dvRoot->addWidget(dvInputBox);
    dvRoot->addWidget(dvControlBox);
    dvRoot->addStretch();
    m_tabs->addTab(dvTab, QStringLiteral("DV"));

    // listed from the system (refreshAudioDevices): text = name, data = what
    // the script opens (AUDIO_DEV_CHOICE)
    m_audioDeviceCombo = new QComboBox(this);
    m_audioDeviceCombo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    m_audioDeviceCombo->setMinimumContentsLength(24);
    m_audioDeviceCombo->setToolTip(QStringLiteral("The audio capture device (%1).\n"
                                                  "Blackmagic: the DeckLink card's own audio (selected on the Decklink tab), at 48 kHz.")
                                       .arg(audioApiName()));
    auto* audioRefreshButton = new QPushButton(styleIcon(QStyle::SP_BrowserReload), QString(), this);
    audioRefreshButton->setProperty("cliAction", QStringLiteral("audio-devices"));
    audioRefreshButton->setIconSize(QSize(20, 20));
    audioRefreshButton->setFixedSize(32, 28);
    audioRefreshButton->setToolTip(QStringLiteral("List the audio devices again"));
    m_audioModeCodecCombo = makeCombo(VrecordOptions::audioModeCodecs());
    labelAudioCodecItems(m_audioModeCodecCombo);
    m_audioModeBitDepthCombo = makeCombo(VrecordOptions::audioBitDepths());
    m_audioModeBitDepthCombo->setToolTip(m_audioBitDepthCombo->toolTip());
    m_audioChannelsCombo = makeCombo(VrecordOptions::audioChannels());
    m_audioSampleRateCombo = makeCombo(VrecordOptions::audioSampleRates());
    auto* audioTab = new QWidget(this);
    auto* audioRoot = new QVBoxLayout(audioTab);
    auto* audioBox = new QGroupBox(QStringLiteral("Audio input options"), audioTab);
    auto* audioLayout = new QGridLayout(audioBox);
    audioLayout->addWidget(new QLabel(QStringLiteral("Select an Audio Device"), audioBox), 0, 0);
    auto* audioDeviceRow = new QHBoxLayout();
    audioDeviceRow->addWidget(m_audioDeviceCombo, 1);
    audioDeviceRow->addWidget(audioRefreshButton);
    audioLayout->addLayout(audioDeviceRow, 1, 0);
    audioLayout->addWidget(new QLabel(QStringLiteral("Select Audio Codec"), audioBox), 0, 1);
    audioLayout->addWidget(m_audioModeCodecCombo, 1, 1);
    audioLayout->addWidget(new QLabel(QStringLiteral("Select Audio Channels"), audioBox), 0, 2);
    audioLayout->addWidget(m_audioChannelsCombo, 1, 2);
    audioLayout->addWidget(new QLabel(QStringLiteral("Select Sampling Rate"), audioBox), 0, 3);
    audioLayout->addWidget(m_audioSampleRateCombo, 1, 3);
    audioLayout->addWidget(new QLabel(QStringLiteral("Bit Depth"), audioBox), 0, 4);
    audioLayout->addWidget(m_audioModeBitDepthCombo, 1, 4);
    audioRoot->addWidget(audioBox);
    audioRoot->addStretch();
    m_tabs->addTab(audioTab, QStringLiteral("Audio"));
    connect(audioRefreshButton, &QPushButton::clicked, this, &MainWindow::refreshAudioDevices);
    // listed the first time the tab (or the Audio input) is used
    connect(m_tabs, &QTabWidget::currentChanged, this, [this, audioTab](int index) {
        if (m_tabs->widget(index) == audioTab && !m_audioListed) {
            refreshAudioDevices();
        }
    });

    // ---- UVC: any capture device the system's capture API reaches
    m_uvcVideoCombo = new QComboBox(this);
    m_uvcAudioCombo = new QComboBox(this);
    m_uvcFormatCombo = makeCombo({Uvc::kAuto});
    m_uvcSizeCombo = makeCombo({Uvc::kAuto});
    m_uvcRateCombo = makeCombo({Uvc::kAuto});
    m_uvcScanCombo = makeCombo(Uvc::scanChoices());
    m_uvcRecordCombo = makeCombo(Uvc::recordChoices());
    for (QComboBox* combo : {m_uvcVideoCombo, m_uvcAudioCombo}) {
        combo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
        combo->setMinimumContentsLength(24);
    }
    m_uvcVideoCombo->setToolTip(QStringLiteral("The capture device (%1): USB capture sticks, HDMI grabbers, webcams ...")
                                    .arg(Uvc::apiName(Uvc::currentApi())));
    m_uvcAudioCombo->setToolTip(QStringLiteral("Its audio device. None: the recording gets a silent stereo track."));
    m_uvcFormatCombo->setToolTip(QStringLiteral("What the device sends: a compressed stream (mjpeg, h264) or raw pixels (yuyv422, nv12, uyvy422 ...).\n"
                                                "Raw formats are lossless but need more USB bandwidth; Auto lets the device choose."));
    m_uvcSizeCombo->setToolTip(QStringLiteral("Picture size the device delivers (the sizes it lists for the format)."));
    m_uvcRateCombo->setToolTip(QStringLiteral("Frames per second (the rates the device lists for the format and size)."));
    m_uvcScanCombo->setToolTip(QStringLiteral("How the recording is flagged. Capture sticks fed from a VCR or camcorder deliver\n"
                                              "interlaced SD as frames: choose the field order of the source (PAL / most DV: top first, NTSC DV: bottom first)."));
    m_uvcRecordCombo->setToolTip(QStringLiteral("Encode: decoded and recorded with the Decklink tab's codec, container, access MP4, framemd5 and QC files.\n"
                                                "Stream copy: the device's own stream (for example MJPEG) into the container untouched -\n"
                                                "no re-encode, but no access MP4, framemd5 or QC files."));
    auto* uvcRefreshButton = new QPushButton(styleIcon(QStyle::SP_BrowserReload), QString(), this);
    uvcRefreshButton->setProperty("cliAction", QStringLiteral("uvc-devices"));
    uvcRefreshButton->setIconSize(QSize(20, 20));
    uvcRefreshButton->setFixedSize(32, 28);
    uvcRefreshButton->setToolTip(QStringLiteral("List the capture devices again"));
    auto* uvcTab = new QWidget(this);
    auto* uvcRoot = new QVBoxLayout(uvcTab);
    auto* uvcIntro = new QLabel(QStringLiteral("Other capture cards and USB devices, through %1. Record, Passthrough and the live preview use this device "
                                               "when Input Mode is UVC; the codec, container and side files follow the Decklink tab.")
                                    .arg(Uvc::apiName(Uvc::currentApi())), uvcTab);
    uvcIntro->setWordWrap(true);
    auto* uvcDeviceBox = new QGroupBox(QStringLiteral("Capture device"), uvcTab);
    auto* uvcDeviceLayout = new QGridLayout(uvcDeviceBox);
    uvcDeviceLayout->addWidget(new QLabel(QStringLiteral("Video device"), uvcDeviceBox), 0, 0);
    uvcDeviceLayout->addWidget(m_uvcVideoCombo, 0, 1);
    uvcDeviceLayout->addWidget(uvcRefreshButton, 0, 2);
    uvcDeviceLayout->addWidget(new QLabel(QStringLiteral("Audio device"), uvcDeviceBox), 1, 0);
    uvcDeviceLayout->addWidget(m_uvcAudioCombo, 1, 1);
    uvcDeviceLayout->setColumnStretch(1, 1);
    auto* uvcModeBox = new QGroupBox(QStringLiteral("Mode"), uvcTab);
    auto* uvcModeLayout = new QGridLayout(uvcModeBox);
    uvcModeLayout->addWidget(new QLabel(QStringLiteral("Format"), uvcModeBox), 0, 0);
    uvcModeLayout->addWidget(m_uvcFormatCombo, 1, 0);
    uvcModeLayout->addWidget(new QLabel(QStringLiteral("Size"), uvcModeBox), 0, 1);
    uvcModeLayout->addWidget(m_uvcSizeCombo, 1, 1);
    uvcModeLayout->addWidget(new QLabel(QStringLiteral("Frame rate"), uvcModeBox), 0, 2);
    uvcModeLayout->addWidget(m_uvcRateCombo, 1, 2);
    uvcModeLayout->addWidget(new QLabel(QStringLiteral("Scan"), uvcModeBox), 0, 3);
    uvcModeLayout->addWidget(m_uvcScanCombo, 1, 3);
    m_uvcFollowCheck = new QCheckBox(QStringLiteral("Follow the input signal (standard, size, frame rate and field order)"), uvcModeBox);
    m_uvcFollowCheck->setToolTip(QStringLiteral("Analog capture devices (GV-USB2 and the like): when the source switches between NTSC and PAL,\n"
                                                "the device is set to the new standard and the preview follows it. The GV-USB2 on Windows\n"
                                                "(size and frame rate on Auto) switches while it runs: the preview keeps going, no restart;\n"
                                                "other devices restart the preview framed for the new standard.\n"
                                                "The field order is read from the moving picture (idet) and the Scan choice follows it.\n"
                                                "A recording in progress is never changed."));
    m_uvcFollowCheck->setChecked(QSettings().value(QStringLiteral("uvc/followSignal"), true).toBool());
    connect(m_uvcFollowCheck, &QCheckBox::toggled, this, [this](bool on) {
        QSettings().setValue(QStringLiteral("uvc/followSignal"), on);
        if (on && m_uvcControls) {
            m_uvcControls->rearmStandardWatch();
        }
        // the running UVC preview opens with or without following the
        // device's switches (BackendController::startUvcPreview): again
        const QRadioButton* uvcRadio = m_inputChoiceRadios.value(QStringLiteral("3"));
        if (uvcRadio && uvcRadio->isChecked() && m_backend.isVideoPreviewActive() && !m_backend.isShellRunning()) {
            m_backend.stopVideoPreview();
            startPreviewQuietly();
        }
    });
    uvcModeLayout->addWidget(m_uvcFollowCheck, 2, 0, 1, 4);
    auto* uvcRecordBox = new QGroupBox(QStringLiteral("Recording"), uvcTab);
    auto* uvcRecordLayout = new QHBoxLayout(uvcRecordBox);
    uvcRecordLayout->addWidget(new QLabel(QStringLiteral("Video"), uvcRecordBox));
    uvcRecordLayout->addWidget(m_uvcRecordCombo);
    auto* uvcRecordNote = new QLabel(QStringLiteral("Encode = as for a card. Stream copy = the device's own video untouched (no access MP4, framemd5 or QC files)."), uvcRecordBox);
    uvcRecordNote->setWordWrap(true);
    uvcRecordLayout->addWidget(uvcRecordNote, 1);
    // VBI pin mode: a device that delivers the vertical blanking interval
    // with the picture (720x608 PAL / 720x512 NTSC, the 32 VBI rows above
    // the picture) is chosen by its size; this box says whether the device
    // offers one and how the VBI rows are treated
    auto* uvcVbiBox = new QGroupBox(QStringLiteral("VBI lines"), uvcTab);
    auto* uvcVbiLayout = new QVBoxLayout(uvcVbiBox);
    m_uvcVbiNote = new QLabel(uvcVbiBox);
    m_uvcVbiNote->setWordWrap(true);
    m_uvcVbiPreviewCheck = makeCheckBox(QStringLiteral("Show the VBI lines in the preview"));
    m_uvcVbiPreviewCheck->setToolTip(QStringLiteral("On: the preview shows the whole frame, the VBI rows (teletext, closed captions, VITC, WSS,\n"
                                                    "test signals) above the picture. Off: the picture only. The recording always keeps them.\n"
                                                    "The scopes read what the preview shows: on, the waveform monitor has the VBI lines too\n"
                                                    "(the vectorscope's and the RGB parade's Active area leave them out)."));
    m_uvcVbiAccessCropCheck = makeCheckBox(QStringLiteral("Leave the VBI lines out of the access MP4"));
    m_uvcVbiAccessCropCheck->setToolTip(QStringLiteral("On: the access MP4 holds the picture only (720x576 / 720x480), for viewing.\n"
                                                       "Off: the whole frame, VBI rows included. The preservation file keeps them either way."));
    uvcVbiLayout->addWidget(m_uvcVbiNote);
    uvcVbiLayout->addWidget(m_uvcVbiPreviewCheck);
    uvcVbiLayout->addWidget(m_uvcVbiAccessCropCheck);
    uvcRoot->addWidget(uvcIntro);
    uvcRoot->addWidget(uvcDeviceBox);
    uvcRoot->addWidget(uvcModeBox);
    uvcRoot->addWidget(uvcVbiBox);
    m_uvcControls = new UvcControls(uvcTab);
    connect(m_uvcControls, &UvcControls::message, this, [this](const QString& text) { appendActivity(text); });
    connect(m_uvcControls, &UvcControls::inputStandardChanged, this, &MainWindow::onUvcStandardChanged);
    connect(&m_backend, &BackendController::uvcFieldOrderDetected, this, &MainWindow::onUvcFieldOrder);
    // its place on this tab; under the input preview too (placeUvcControls)
    m_uvcControlsTabSlot = new QVBoxLayout();
    m_uvcControlsTabSlot->setContentsMargins(0, 0, 0, 0);
    m_uvcControlsTabSlot->addWidget(m_uvcControls);
    uvcRoot->addLayout(m_uvcControlsTabSlot);
    uvcRoot->addWidget(uvcRecordBox);
    uvcRoot->addStretch();
    m_uvcTab = uvcTab;
    m_tabs->addTab(uvcTab, QStringLiteral("UVC"));
    connect(uvcRefreshButton, &QPushButton::clicked, this, &MainWindow::refreshUvcDevices);
    // the device list costs a second or two: listed the first time the tab
    // (or the UVC input) is used, not at start-up
    connect(m_tabs, &QTabWidget::currentChanged, this, [this, uvcTab](int index) {
        // the page, not its scroll area (was widget(index): never the tab,
        // so the list waited for the Input Mode or the refresh button)
        if (tabPage(m_tabs, index) == uvcTab && !m_uvcListed) {
            refreshUvcDevices();
        }
        placeUvcControls();
    });

    // ---- AJA: AJA capture cards through vrecord-aja (AJA's NTV2 SDK)
    m_ajaCardCombo = new QComboBox(this);
    m_ajaCardCombo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    m_ajaCardCombo->setMinimumContentsLength(24);
    m_ajaCardCombo->setToolTip(QStringLiteral("The AJA card to capture from (Kona, Io, Corvid, T-TAP Pro ...)"));
    m_ajaVideoInputCombo = makeCombo(VrecordOptions::ajaVideoInputs());
    m_ajaVideoInputCombo->setToolTip(QStringLiteral("The card's input the picture comes from. Inputs the chosen card does not have are greyed out."));
    m_ajaAudioInputCombo = makeCombo(VrecordOptions::ajaAudioInputs());
    m_ajaAudioInputCombo->setToolTip(QStringLiteral("Where the sound comes from. Auto: as the video input (SDI or HDMI embedded audio; analog audio for an analog video input)."));
    m_ajaSetupCombo = makeCombo(VrecordOptions::ajaNtscSetups());
    m_ajaSetupCombo->setToolTip(QStringLiteral("Analog NTSC inputs: the source's black level - 7.5 IRE setup (North America) or 0 IRE (Japan)."));
    m_ajaComponentCombo = makeCombo(VrecordOptions::ajaComponentLevels());
    m_ajaComponentCombo->setToolTip(QStringLiteral("Analog component inputs: SMPTE levels or Betacam levels (Betacam SP decks with 7.5 IRE setup)."));
    auto* ajaRefreshButton = new QPushButton(styleIcon(QStyle::SP_BrowserReload), QString(), this);
    ajaRefreshButton->setProperty("cliAction", QStringLiteral("aja-devices"));
    ajaRefreshButton->setIconSize(QSize(20, 20));
    ajaRefreshButton->setFixedSize(32, 28);
    ajaRefreshButton->setToolTip(QStringLiteral("List the AJA cards again"));
    auto* ajaTab = new QWidget(this);
    auto* ajaRoot = new QVBoxLayout(ajaTab);
    auto* ajaIntro = new QLabel(QStringLiteral("AJA capture cards (Kona, Io, Corvid, T-TAP Pro ...) through AJA's NTV2 SDK. Record, Passthrough, "
                                               "Audio Check and the live preview use this card when Input Mode is AJA; the standard, bit depth, "
                                               "capture channels, channel mapping, aspect ratio, codec, container and side files follow the "
                                               "Decklink tab. SD and HD standards (UHD / 4K not yet). The card needs AJA's driver: AJA's "
                                               "installer on Windows and macOS, the ajantv2 kernel module on Linux."), ajaTab);
    ajaIntro->setWordWrap(true);
    auto* ajaCardBox = new QGroupBox(QStringLiteral("Card"), ajaTab);
    auto* ajaCardLayout = new QGridLayout(ajaCardBox);
    ajaCardLayout->addWidget(new QLabel(QStringLiteral("Card"), ajaCardBox), 0, 0);
    ajaCardLayout->addWidget(m_ajaCardCombo, 0, 1);
    ajaCardLayout->addWidget(ajaRefreshButton, 0, 2);
    m_ajaDetailsLabel = new QLabel(ajaCardBox);
    m_ajaDetailsLabel->setWordWrap(true);
    m_ajaDetailsLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
    ajaCardLayout->addWidget(m_ajaDetailsLabel, 1, 1, 1, 2);
    ajaCardLayout->setColumnStretch(1, 1);
    auto* ajaInputBox = new QGroupBox(QStringLiteral("Input"), ajaTab);
    auto* ajaInputLayout = new QGridLayout(ajaInputBox);
    ajaInputLayout->addWidget(new QLabel(QStringLiteral("Video input"), ajaInputBox), 0, 0);
    ajaInputLayout->addWidget(m_ajaVideoInputCombo, 1, 0);
    ajaInputLayout->addWidget(new QLabel(QStringLiteral("Audio input"), ajaInputBox), 0, 1);
    ajaInputLayout->addWidget(m_ajaAudioInputCombo, 1, 1);
    ajaInputLayout->addWidget(new QLabel(QStringLiteral("NTSC setup (analog)"), ajaInputBox), 0, 2);
    ajaInputLayout->addWidget(m_ajaSetupCombo, 1, 2);
    ajaInputLayout->addWidget(new QLabel(QStringLiteral("Component levels (analog)"), ajaInputBox), 0, 3);
    ajaInputLayout->addWidget(m_ajaComponentCombo, 1, 3);
    ajaRoot->addWidget(ajaIntro);
    ajaRoot->addWidget(ajaCardBox);
    ajaRoot->addWidget(ajaInputBox);
    ajaRoot->addStretch();
    m_tabs->addTab(ajaTab, QStringLiteral("AJA"));
    connect(ajaRefreshButton, &QPushButton::clicked, this, &MainWindow::refreshAjaDevices);
    // listed the first time the tab (or the AJA input) is used
    connect(m_tabs, &QTabWidget::currentChanged, this, [this, ajaTab](int index) {
        if (tabPage(m_tabs, index) == ajaTab && !m_ajaListed) {
            refreshAjaDevices();
        }
    });

    m_waveformScaleCombo = makeCombo(VrecordOptions::waveformScales());
    m_signalViewCombo = makeCombo(VrecordOptions::signalViews());
    m_signalIntCombo = makeCombo(VrecordOptions::signalInterlacements());
    m_ntsc43SarCombo = makeCombo(VrecordOptions::ntsc43Sars());
    m_ntsc169SarCombo = makeCombo(VrecordOptions::ntsc169Sars());
    m_pal43SarCombo = makeCombo(VrecordOptions::pal43Sars());
    m_pal169SarCombo = makeCombo(VrecordOptions::pal169Sars());
    m_ccVttCheck = makeCheckBox(QStringLiteral("Make a webVTT"));
    m_ccSrtCheck = makeCheckBox(QStringLiteral("Make an SRT"));
    m_capToMp4Check = makeCheckBox(QStringLiteral("Wrap captions into Access MP4 file"));
    m_mediaIdTypeEdit = makeLineEdit();
    m_webVttExtraEdit = makeLineEdit();
    m_colorSafeCheck = makeCheckBox(QStringLiteral("Enable color free alerts"));
    m_misrcLinkCheck = makeCheckBox(QStringLiteral("Link with MISRC GUI (stop link on this computer)"));
    m_misrcLinkCheck->setToolTip(QStringLiteral("Connect to MISRC GUI on this computer (127.0.0.1): its recording stops can stop vrecord's, "
                                                "and vrecord's stops are sent to MISRC GUI (it follows them with Follow external stop on)"));
    {
        const QList<QPair<QString, QString>> reasons{
            {QStringLiteral("level"), QStringLiteral("Level autostop (tape end)")},
            {QStringLiteral("dropout"), QStringLiteral("Dropout stop (frame errors, missed frames)")},
            {QStringLiteral("timer"), QStringLiteral("Record time limit")},
            {QStringLiteral("manual"), QStringLiteral("Stop button")},
            {QStringLiteral("other"), QStringLiteral("Other stops (remote, device, disk, error, MISRC GUI closed)")}};
        for (const auto& r : reasons) {
            QCheckBox* check = makeCheckBox(r.second);
            check->setToolTip(QStringLiteral("Stop vrecord's recording when MISRC GUI's recording stops this way (reason \"%1\")").arg(r.first));
            m_misrcStopChecks.insert(r.first, check);
        }
    }
    m_misrcLinkStatus = new QLabel(QStringLiteral("Off"), this);
    m_misrcLinkStatus->setTextInteractionFlags(Qt::TextSelectableByMouse);
    m_themeCombo = makeCombo(VrecordOptions::themes());
    m_invertPhase2Check = makeCheckBox(QStringLiteral("Invert channel 2"));
    m_invertPhase4Check = makeCheckBox(QStringLiteral("Invert channel 4"));
    m_ffmpegStatusText = new QPlainTextEdit(this);
    m_ffmpegStatusText->setReadOnly(true);
    m_environmentText = new QPlainTextEdit(this);
    m_environmentText->setReadOnly(true);

    auto* configTab = new QWidget(this);
    auto* configRoot = new QVBoxLayout(configTab);
    auto* prefTabs = new QTabWidget(configTab);
    auto* playerPage = new QWidget(prefTabs);
    auto* playerForm = new QFormLayout(playerPage);
    playerForm->addRow(QStringLiteral("Select Waveform Scale"), m_waveformScaleCombo);
    playerForm->addRow(QStringLiteral("Select Video Scale"), m_signalViewCombo);
    playerForm->addRow(QStringLiteral("Force Interlacement"), m_signalIntCombo);
    playerForm->addRow(new QLabel(QStringLiteral("Monitor Audio is on the Decklink page."), playerPage));
    prefTabs->addTab(playerPage, QStringLiteral("Player"));
    auto* aspectPage = new QWidget(prefTabs);
    auto* aspectForm = new QFormLayout(aspectPage);
    aspectForm->addRow(QStringLiteral("NTSC 4/3"), m_ntsc43SarCombo);
    aspectForm->addRow(QStringLiteral("NTSC 16/9"), m_ntsc169SarCombo);
    aspectForm->addRow(QStringLiteral("PAL 4/3"), m_pal43SarCombo);
    aspectForm->addRow(QStringLiteral("PAL 16/9"), m_pal169SarCombo);
    prefTabs->addTab(aspectPage, QStringLiteral("Aspect Ratio"));
    auto* ccPage = new QWidget(prefTabs);
    auto* ccLayout = new QVBoxLayout(ccPage);
    ccLayout->addWidget(m_ccVttCheck);
    ccLayout->addWidget(m_ccSrtCheck);
    ccLayout->addWidget(m_capToMp4Check);
    ccLayout->addStretch();
    prefTabs->addTab(ccPage, QStringLiteral("Closed Captioning"));
    auto* fadgiPage = new QWidget(prefTabs);
    auto* fadgiForm = new QFormLayout(fadgiPage);
    fadgiForm->addRow(QStringLiteral("Media Identifier Type"), m_mediaIdTypeEdit);
    fadgiForm->addRow(QStringLiteral("Additional FADGI WebVTT header details"), m_webVttExtraEdit);
    prefTabs->addTab(fadgiPage, QStringLiteral("FADGI WebVTT header"));
    auto* colorPage = new QWidget(prefTabs);
    auto* colorLayout = new QVBoxLayout(colorPage);
    colorLayout->addWidget(m_colorSafeCheck);
    colorLayout->addStretch();
    prefTabs->addTab(colorPage, QStringLiteral("Color Options"));
    auto* misrcPage = new QWidget(prefTabs);
    auto* misrcLayout = new QVBoxLayout(misrcPage);
    misrcLayout->addWidget(m_misrcLinkCheck);
    auto* misrcStatusRow = new QHBoxLayout();
    misrcStatusRow->addWidget(new QLabel(QStringLiteral("Link:"), misrcPage));
    misrcStatusRow->addWidget(m_misrcLinkStatus, 1);
    misrcLayout->addLayout(misrcStatusRow);
    misrcLayout->addWidget(new QLabel(QStringLiteral("Stop this recording when MISRC GUI's recording stops because of:"), misrcPage));
    for (const QString& key : MisrcStopLink::reasonGroups()) {
        misrcLayout->addWidget(m_misrcStopChecks.value(key));
    }
    auto* misrcNote = new QLabel(QStringLiteral("vrecord's own stops (Stop Recording, recording time, errors) are always sent over the link; "
                                                "MISRC GUI follows them when Follow external stop is on in its Record Control window."),
                                 misrcPage);
    misrcNote->setWordWrap(true);
    misrcLayout->addWidget(misrcNote);
    misrcLayout->addStretch();
    prefTabs->addTab(misrcPage, QStringLiteral("MISRC GUI"));
    auto* themePage = new QWidget(prefTabs);
    auto* themeForm = new QFormLayout(themePage);
    themeForm->addRow(QStringLiteral("Select Theme"), m_themeCombo);
    prefTabs->addTab(themePage, QStringLiteral("Themes"));
    prefTabs->addTab(buildUpdatesPage(prefTabs), QStringLiteral("Updates"));

    auto* lowerConfigRow = new QHBoxLayout();
    auto* invertBox = new QGroupBox(QStringLiteral("Invert Audio Phase"), configTab);
    auto* invertLayout = new QVBoxLayout(invertBox);
    invertLayout->addWidget(new QLabel(QStringLiteral("WARNING: Do not use this option unless required"), invertBox));
    invertLayout->addWidget(m_invertPhase2Check);
    invertLayout->addWidget(m_invertPhase4Check);
    // installed / deployed components: the GTK version's tick lights, for
    // the required parts as well as the optional tools
    auto* toolsBox = new QGroupBox(QStringLiteral("Installed components"), configTab);
    auto* toolsLayout = new QVBoxLayout(toolsBox);
    m_componentsPanel = new QWidget(toolsBox);
    m_componentsGrid = new QGridLayout(m_componentsPanel);
    m_componentsGrid->setContentsMargins(0, 0, 0, 0);
    m_componentsGrid->setHorizontalSpacing(8);
    m_componentsGrid->setVerticalSpacing(2);
    toolsLayout->addWidget(m_componentsPanel);
    auto* componentsFooter = new QHBoxLayout();
    m_componentsSummary = new QLabel(QStringLiteral("Checking ..."), toolsBox);
    m_componentsRecheck = new QPushButton(styleIcon(QStyle::SP_BrowserReload), QString(), toolsBox);
    m_componentsRecheck->setProperty("cliAction", QStringLiteral("components"));
    m_componentsRecheck->setIconSize(QSize(20, 20));
    m_componentsRecheck->setFixedSize(40, 30);
    m_componentsRecheck->setToolTip(QStringLiteral("Check the installed components again"));
    m_componentsRecheck->setAccessibleName(QStringLiteral("Re-check"));
    componentsFooter->addWidget(m_componentsSummary, 1);
    componentsFooter->addWidget(m_componentsRecheck);
    toolsLayout->addLayout(componentsFooter);
    toolsLayout->addStretch(1);
    connect(m_componentsRecheck, &QPushButton::clicked, this, &MainWindow::refreshComponents);
    auto* statusBox = new QGroupBox(QStringLiteral("FFmpeg Status"), configTab);
    auto* statusLayout = new QVBoxLayout(statusBox);
    statusLayout->addWidget(m_ffmpegStatusText);
    auto* envBox = new QGroupBox(QStringLiteral("Environment"), configTab);
    auto* envLayout = new QVBoxLayout(envBox);
    envLayout->addWidget(m_environmentText);
    lowerConfigRow->addWidget(invertBox);
    lowerConfigRow->addWidget(toolsBox);
    lowerConfigRow->addWidget(statusBox);
    lowerConfigRow->addWidget(envBox);
    configRoot->addWidget(prefTabs);
    configRoot->addLayout(lowerConfigRow);
    m_tabs->addTab(configTab, QStringLiteral("Config"));

    m_previewRelayCheck = makeCheckBox(QStringLiteral("Relay live feed to the device output"));
    m_videoOutputDeviceCombo = new QComboBox(this);
    m_relayDeviceCombo = new QComboBox(this);
    m_outputStandardCombo = makeCombo(QStringList{QStringLiteral("Auto (match file)")} + VrecordOptions::standards());
    m_outputScalingCombo = makeCombo(PlayoutConversion::scalingChoices());
    m_outputRateCombo = makeCombo(PlayoutConversion::rateChoices());
    m_gpuDecodeCheck = makeCheckBox(QStringLiteral("GPU decode"));
    m_previewInfoText = new QPlainTextEdit(this);
    m_previewInfoText->setReadOnly(true);
    m_autosaveTimer = new QTimer(this);
    m_autosaveTimer->setSingleShot(true);
    m_autosaveTimer->setInterval(700);
    connect(m_autosaveTimer, &QTimer::timeout, this, [this] {
        QString error;
        if (!m_backend.saveConfig(m_config, &error)) {
            statusBar()->showMessage(error, 5000);
        }
    });
    m_feedTimer = new QTimer(this);
    m_feedTimer->setInterval(100);
    auto* previewTab = new QWidget(this);
    auto* previewRoot = new QHBoxLayout(previewTab);
    auto* livePreviewBox = new QGroupBox(QStringLiteral("Live input preview"), previewTab);
    auto* livePreviewLayout = new QVBoxLayout(livePreviewBox);
    auto* outputDeviceBox = new QGroupBox(QStringLiteral("Live output preview"), previewTab);
    auto* outputDeviceLayout = new QVBoxLayout(outputDeviceBox);
    m_inputView = new VideoView(livePreviewBox);
    m_outputView = new VideoView(outputDeviceBox);
    m_outputView->clearFrame(QStringLiteral("No hardware output running"));
    // icon only (the name is the tooltip), the size of the Deck Control transport
    const QSize transportIconSize(24, 24);
    const QSize transportButtonSize(40, 30);
    m_playPauseButton = new QPushButton(styleIcon(QStyle::SP_MediaPlay), QString(), outputDeviceBox);
    m_playPauseButton->setProperty("cliAction", QStringLiteral("pause"));
    m_playPauseButton->setToolTip(QStringLiteral("Play / Pause (holds the exact frame)"));
    m_playPauseButton->setIconSize(transportIconSize);
    m_playPauseButton->setFixedSize(transportButtonSize);
    auto* btnBack100 = new QPushButton(styleIcon(QStyle::SP_MediaSkipBackward), QString(), outputDeviceBox);
    btnBack100->setProperty("cliAction", QStringLiteral("step"));
    btnBack100->setToolTip(QStringLiteral("Step back 100 frames"));
    btnBack100->setIconSize(transportIconSize);
    btnBack100->setFixedSize(transportButtonSize);
    auto* btnBack1 = new QPushButton(styleIcon(QStyle::SP_ArrowLeft), QString(), outputDeviceBox);
    btnBack1->setProperty("cliAction", QStringLiteral("step"));
    btnBack1->setToolTip(QStringLiteral("Step back 1 frame"));
    btnBack1->setIconSize(transportIconSize);
    btnBack1->setFixedSize(transportButtonSize);
    auto* btnFwd1 = new QPushButton(styleIcon(QStyle::SP_ArrowRight), QString(), outputDeviceBox);
    btnFwd1->setProperty("cliAction", QStringLiteral("step"));
    btnFwd1->setToolTip(QStringLiteral("Step forward 1 frame"));
    btnFwd1->setIconSize(transportIconSize);
    btnFwd1->setFixedSize(transportButtonSize);
    auto* btnFwd100 = new QPushButton(styleIcon(QStyle::SP_MediaSkipForward), QString(), outputDeviceBox);
    btnFwd100->setProperty("cliAction", QStringLiteral("step"));
    btnFwd100->setToolTip(QStringLiteral("Step forward 100 frames"));
    btnFwd100->setIconSize(transportIconSize);
    btnFwd100->setFixedSize(transportButtonSize);
    m_seekSlider = new QSlider(Qt::Horizontal, outputDeviceBox);
    m_seekSlider->setProperty("cliAction", QStringLiteral("seek"));
    // whole seconds: arrow keys step 1 s, a click on the groove 10 s
    m_seekSlider->setRange(0, 0);
    m_seekSlider->setSingleStep(1);
    m_seekSlider->setPageStep(10);
    // counter: one editable timecode and the duration, monospace and fixed
    // width so nothing shifts. Editing applies live: type over the digits,
    // or wheel / Up / Down on the HH, MM, SS or FF part, and the output seeks
    // (debounced) without pressing Enter. The play / pause button carries
    // the transport state, so the bar holds no state or frame field.
    m_counterPanel = new QFrame(outputDeviceBox);
    m_counterPanel->setFrameShape(QFrame::StyledPanel);
    m_counterPanel->setFrameShadow(QFrame::Sunken);
    m_counterPanel->setBackgroundRole(QPalette::Base);
    m_counterPanel->setAutoFillBackground(true);
    // One face at one pixel size on every platform: the bundled DejaVu Sans
    // Mono (the system fixed font is DejaVu, Menlo or Courier New depending
    // on where this runs, each with its own widths). The box is measured
    // from the digits: the same space left and right of them, and one
    // character cell between the position, the slash and the duration.
    const QString positionText = QStringLiteral("00:00:00:00");
    const QString durationText = QStringLiteral("/ 00:00:00:00");
    const int counterMargin = 3;    // panel layout: left / right
    const int digitPad = 5;         // around the digits: the edit's outline, padding and text margin
    QFont counterFont = [] {
        static const QString family = [] {
            const int id = QFontDatabase::addApplicationFont(QStringLiteral(":/fonts/DejaVuSansMono.ttf"));
            return id >= 0 ? QFontDatabase::applicationFontFamilies(id).value(0) : QString();
        }();
        QFont font = family.isEmpty() ? QFontDatabase::systemFont(QFontDatabase::FixedFont) : QFont(family);
        font.setStyleHint(QFont::Monospace);
        font.setFixedPitch(true);
        font.setKerning(false);
        font.setPixelSize(15);
        return font;
    }();
    const QFontMetrics counterMetrics(counterFont);
    const int digitCell = counterMetrics.horizontalAdvance(QLatin1Char('0'));
    const int positionWidth = counterMetrics.horizontalAdvance(positionText) + 2 * digitPad;
    // the slash starts one cell after the position's last digit
    const int slashPad = qMax(0, digitCell - digitPad);
    const int durationWidth = slashPad + counterMetrics.horizontalAdvance(durationText) + digitPad;
    const int counterBoxHeight = transportButtonSize.height();
    const int counterBoxWidth = 2 * m_counterPanel->frameWidth() + 2 * counterMargin + positionWidth + durationWidth;
    const int counterRowHeight = counterBoxHeight - 2 * m_counterPanel->frameWidth();
    // digits have no descenders, so a line centred in the box leaves them
    // high: drop them until the space above and below is the same
    const QRect digitInk = counterMetrics.tightBoundingRect(QStringLiteral("0"));
    const int digitDrop = qBound(0, ((counterMetrics.descent() - counterMetrics.ascent()) - (digitInk.top() + digitInk.bottom())) / 2, 3);
    m_timecodeEdit = new QLineEdit(QStringLiteral("00:00:00:00"), m_counterPanel);
    m_timecodeEdit->setProperty("cliAction", QStringLiteral("seek"));
    m_timecodeEdit->setFont(counterFont);
    m_timecodeEdit->setInputMask(QStringLiteral("99:99:99:99"));
    m_timecodeEdit->setAlignment(Qt::AlignCenter);
    m_timecodeEdit->setFixedSize(positionWidth, counterRowHeight);
    m_timecodeEdit->setTextMargins(0, 2 * digitDrop, 0, 0);
    // editable look without a heavy box: a thin outline on hover, the
    // highlight colour while editing
    m_timecodeEdit->setStyleSheet(QStringLiteral(
        "QLineEdit { border: 1px solid transparent; border-radius: 3px; background: transparent; padding: 0px 1px; }"
        "QLineEdit:hover { border-color: palette(mid); }"
        "QLineEdit:focus { border-color: palette(highlight); background: palette(base); }"));
    m_timecodeEdit->setToolTip(QStringLiteral("Position (HH:MM:SS:FF) - edits seek live.\n"
                                              "Type over the digits, or scroll / Up / Down on the hours, minutes,\n"
                                              "seconds or frames to step that part (Shift: x10). Esc returns to the readout."));
    m_timecodeEdit->installEventFilter(this);
    m_timecodeSeekTimer = new QTimer(this);
    m_timecodeSeekTimer->setSingleShot(true);
    m_timecodeSeekTimer->setInterval(250);
    // the duration: same face and size, dimmed, on the same baseline
    m_positionLabel = new QLabel(durationText, m_counterPanel);
    m_positionLabel->setFont(counterFont);
    m_positionLabel->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    m_positionLabel->setContentsMargins(slashPad, 2 * digitDrop, digitPad, 0);
    m_positionLabel->setFixedSize(durationWidth, counterRowHeight);
    m_positionLabel->setToolTip(QStringLiteral("Duration"));
    // the deck timecode readout: the same face and size, the same box height
    m_deckTimecodeLabel->setFont(counterFont);
    m_deckTimecodeLabel->setFixedWidth(positionWidth);
    m_deckTimecodeLabel->setContentsMargins(0, 2 * digitDrop, 0, 0);
    m_deckTimecodeLabel->parentWidget()->setFixedHeight(counterBoxHeight);
    m_previewToggleButton = new QPushButton(styleIcon(QStyle::SP_MediaPlay), QStringLiteral("Start Preview"), livePreviewBox);
    m_previewToggleButton->setProperty("cliAction", QStringLiteral("preview"));
    m_previewToggleButton->setIconSize(QSize(20, 20));
    m_activityText = new QPlainTextEdit(livePreviewBox);
    m_activityText->setReadOnly(true);
    m_activityText->setMaximumBlockCount(400);
    m_testSignalOutputCheck = makeCheckBox(QStringLiteral("Test signal output"));
    // SMPTE / EBU side by side per level: quick to switch between
    m_testPatternCombo = makeCombo({QStringLiteral("SMPTE SD Bars (75%)"),
                                    QStringLiteral("EBU Bars (75%)"),
                                    QStringLiteral("SMPTE SD Bars (100%)"),
                                    QStringLiteral("EBU Bars (100%)"),
                                    QStringLiteral("SMPTE RP 219 \"HDTV\" Bars (75%)"),
                                    QStringLiteral("SMPTE RP 219 \"UHDTV\" Bars (75%, BT.2020)"),
                                    QStringLiteral("BT.2111 HDR Bars (HLG 1080p)"),
                                    QStringLiteral("BT.2111 HDR Bars (PQ 1080p)"),
                                    QStringLiteral("BT.2111 HDR Bars (HLG 2160p)"),
                                    QStringLiteral("BT.2111 HDR Bars (PQ 2160p)"),
                                    QStringLiteral("FFmpeg Bars"),
                                    QStringLiteral("Test Pattern"),
                                    QStringLiteral("RGB Bars"),
                                    QStringLiteral("YUV Bars"),
                                    QStringLiteral("Black"),
                                    QStringLiteral("White"),
                                    QStringLiteral("PLUGE"),
                                    QStringLiteral("Grid")});
    m_testAudioCombo = makeCombo({QStringLiteral("1 kHz Tone"), QStringLiteral("Stereo 1k/440"), QStringLiteral("Silence")});
    m_outputInfoText = new QPlainTextEdit(this);
    m_outputInfoText->setReadOnly(true);
    m_outputMeter = new LevelMeter(this);
    m_outputMeter->setTitle(QStringLiteral("Out"));
    m_previewMeter->setTitle(QStringLiteral("In"));
    m_previewMeter->setPairOnly(true);   // 2 channels wide: the monitored pair
    m_monitorPairCombo = makeCombo({QStringLiteral("1/2"), QStringLiteral("3/4"), QStringLiteral("5/6"), QStringLiteral("7/8"),
                                    QStringLiteral("9/10"), QStringLiteral("11/12"), QStringLiteral("13/14"), QStringLiteral("15/16")});
    m_monitorPairCombo->setToolTip(QStringLiteral("Stereo pair to monitor: highlighted on the meters and sent to the relay output.\n"
                                                  "1/2 is the usual stereo of most sources."));

    // ---- input side: picture with its meters beside it
    livePreviewLayout->addWidget(new QLabel(QStringLiteral("Input preview (native frame rate, straight from the capture)"), livePreviewBox));
    auto* inputPictureRow = new QHBoxLayout();
    inputPictureRow->addWidget(m_inputView, 1);
    inputPictureRow->addWidget(m_previewMeter);
    livePreviewLayout->addLayout(inputPictureRow);
    auto* inputControlRow = new QHBoxLayout();
    inputControlRow->addWidget(m_previewToggleButton, 1);
    inputControlRow->addWidget(new QLabel(QStringLiteral("Monitor pair"), livePreviewBox));
    inputControlRow->addWidget(m_monitorPairCombo);
    livePreviewLayout->addLayout(inputControlRow);
    // under the picture, two tabs: Device Controls (Input Mode UVC: input,
    // standard, picture, signal - placeUvcControls) and Scopes (waveform
    // monitor, vectorscope, RGB parade from tbc-tools / MISRC GUI)
    m_underPreviewTabs = new QTabWidget(livePreviewBox);
    auto* devicePage = new QWidget(m_underPreviewTabs);
    m_uvcControlsPreviewSlot = new QVBoxLayout(devicePage);
    m_uvcControlsPreviewSlot->setContentsMargins(0, 4, 0, 0);
    auto* devicePageLayout = m_uvcControlsPreviewSlot;
    m_underPreviewTabs->addTab(devicePage, QStringLiteral("Device Controls"));
    m_scopeHub = new ScopeHub(this);
    if (!m_scopeHub->start()) {
        appendActivity(QStringLiteral("scopes: could not listen on 127.0.0.1 - the scopes get no picture"));
    }
    m_scopeDock = new ScopeDock(m_scopeHub, m_underPreviewTabs);
    m_underPreviewTabs->addTab(m_scopeDock, QStringLiteral("Scopes"));
    m_underPreviewTabs->setCurrentIndex(qBound(0, QSettings().value(QStringLiteral("scopes/underPreviewTab"), 1).toInt(), 1));
    connect(m_underPreviewTabs, &QTabWidget::currentChanged, this, [](int index) {
        QSettings().setValue(QStringLiteral("scopes/underPreviewTab"), index);
    });
    livePreviewLayout->addWidget(m_underPreviewTabs, 1);
    // the device page's controls sit at its top
    devicePageLayout->addStretch(1);

    // the preview feeds the scopes (Scopes on): the next preview start
    // carries the feed; switching it restarts a running preview
    const auto applyScopeOutput = [this] {
        m_backend.setScopeOutput(m_scopeDock->scopesEnabled() ? m_scopeHub->feedUrl() : QString());
    };
    applyScopeOutput();
    connect(m_scopeDock, &ScopeDock::scopesEnabledChanged, this, [this, applyScopeOutput](bool on) {
        applyScopeOutput();
        appendActivity(on ? QStringLiteral("scopes on: the preview feeds them") : QStringLiteral("scopes off"));
        if (m_backend.isVideoPreviewActive() && !m_backend.isShellRunning()) {
            m_backend.stopVideoPreview();
            startPreviewQuietly();
        }
    });
    connect(&m_backend, &BackendController::scopeFeedStarted, m_scopeHub, &ScopeHub::expect);
    connect(&m_backend, &BackendController::scopeSourceChanged, m_scopeHub, &ScopeHub::setSource);
    // the Aspect box also changes from the input (WSS) and with the standard
    connect(m_aspectRatioCombo, &QComboBox::currentTextChanged, this, [this] {
        m_scopeHub->setDisplayAspect(sdAspect().startsWith(QStringLiteral("16/9")) ? 16.0 / 9.0 : 4.0 / 3.0);
    });

    // ---- output side, laid out like the input side: caption, picture with
    // its meters (level with the input picture), transport under it, then
    // the devices and the generator / standard block
    outputDeviceLayout->addWidget(new QLabel(QStringLiteral("Output preview (what the hardware output is playing)"), outputDeviceBox));
    // picture + meter, and under them the transport (centred under the
    // picture) and the channel pair (under the meter)
    auto* outputPictureGrid = new QGridLayout();
    outputPictureGrid->setContentsMargins(0, 0, 0, 0);
    outputPictureGrid->setHorizontalSpacing(outputDeviceLayout->spacing());
    outputPictureGrid->addWidget(m_outputView, 0, 0);
    outputPictureGrid->addWidget(m_outputMeter, 0, 1);
    outputPictureGrid->setColumnStretch(0, 1);
    outputDeviceLayout->addLayout(outputPictureGrid);
    auto* transportRow = new QHBoxLayout();
    transportRow->setSpacing(4);
    transportRow->addStretch(1);
    transportRow->addWidget(btnBack100);
    transportRow->addWidget(btnBack1);
    transportRow->addWidget(m_playPauseButton);
    transportRow->addWidget(btnFwd1);
    transportRow->addWidget(btnFwd100);
    // the counter to the right of the buttons, the height of the buttons
    transportRow->addSpacing(10);
    auto* counterRow = new QHBoxLayout(m_counterPanel);
    counterRow->setContentsMargins(counterMargin, 0, counterMargin, 0);
    counterRow->setSpacing(0);
    counterRow->addWidget(m_timecodeEdit);
    counterRow->addWidget(m_positionLabel);
    m_counterPanel->setFixedSize(counterBoxWidth, counterBoxHeight);
    m_counterPanel->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    transportRow->addWidget(m_counterPanel);
    // the output's channel pair, as Monitor pair is for the input: the
    // picker under the meter, its "CH" label at the end of the transport row
    auto* outputPairLabel = new QLabel(QStringLiteral("CH"), outputDeviceBox);
    m_outputPairCombo = makeCombo({QStringLiteral("1/2"), QStringLiteral("3/4"), QStringLiteral("5/6"), QStringLiteral("7/8"),
                                   QStringLiteral("9/10"), QStringLiteral("11/12"), QStringLiteral("13/14"), QStringLiteral("15/16")});
    m_outputPairCombo->setToolTip(QStringLiteral("Audio channels of the playout file sent to the output's channels 1/2.\n"
                                                 "Files with up to 2 channels play as they are; a pair the file does not have plays 1/2."));
    outputPairLabel->setToolTip(m_outputPairCombo->toolTip());
    m_outputPairCombo->setFixedHeight(transportButtonSize.height());
    // exactly the meter's width: the output picture stays the size of the input one
    m_outputPairCombo->setFixedWidth(m_outputMeter->sizeHint().width());
    m_outputPairCombo->view()->setMinimumWidth(m_outputPairCombo->view()->sizeHintForColumn(0) + 2 * m_outputPairCombo->view()->frameWidth() + 8);
    transportRow->addStretch(1);
    transportRow->addWidget(outputPairLabel);
    outputPictureGrid->addLayout(transportRow, 1, 0);
    outputPictureGrid->addWidget(m_outputPairCombo, 1, 1);
    outputDeviceLayout->addWidget(m_seekSlider);
    auto* deviceGrid = new QGridLayout();
    deviceGrid->addWidget(new QLabel(QStringLiteral("Hardware output device"), outputDeviceBox), 0, 0);
    deviceGrid->addWidget(new QLabel(QStringLiteral("Relay output device"), outputDeviceBox), 0, 1);
    deviceGrid->addWidget(m_videoOutputDeviceCombo, 1, 0);
    deviceGrid->addWidget(m_relayDeviceCombo, 1, 1);
    deviceGrid->addWidget(m_previewRelayCheck, 2, 0);
    deviceGrid->addWidget(m_testSignalOutputCheck, 2, 1);
    deviceGrid->setColumnStretch(0, 1);
    deviceGrid->setColumnStretch(1, 1);
    outputDeviceLayout->addLayout(deviceGrid);
    auto* generatorBox = new QGroupBox(QStringLiteral("Output standard, generator and file conversion"), outputDeviceBox);
    // row 1: compact standard, pattern and audio; row 2: file playout conversion
    auto* generatorLayout = new QVBoxLayout(generatorBox);
    generatorLayout->setSpacing(4);
    auto* generatorRow = new QHBoxLayout();
    generatorLayout->addLayout(generatorRow);
    m_outputStandardCombo->setSizeAdjustPolicy(QComboBox::AdjustToContents);
    m_outputStandardCombo->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    generatorRow->addWidget(new QLabel(QStringLiteral("Standard"), generatorBox));
    generatorRow->addWidget(m_outputStandardCombo);
    generatorRow->addSpacing(8);
    generatorRow->addWidget(new QLabel(QStringLiteral("Pattern"), generatorBox));
    generatorRow->addWidget(m_testPatternCombo, 3);
    generatorRow->addSpacing(8);
    generatorRow->addWidget(new QLabel(QStringLiteral("Audio"), generatorBox));
    generatorRow->addWidget(m_testAudioCombo, 1);
    m_outputStandardCombo->setToolTip(QStringLiteral("Standard sent to the hardware output for file playout and the test signal.\n"
                                                     "Auto plays files in their native mode; relay on = the output follows the input."));
    // file playout cross conversion: how a file that is not in the output
    // mode gets there (size / aspect, frame rate; deinterlace and
    // re-interlace follow the scan of the file and the output)
    auto* conversionRow = new QHBoxLayout();
    generatorLayout->addLayout(conversionRow);
    conversionRow->addWidget(new QLabel(QStringLiteral("Scaling"), generatorBox));
    conversionRow->addWidget(m_outputScalingCombo, 1);
    conversionRow->addSpacing(8);
    conversionRow->addWidget(new QLabel(QStringLiteral("Frame rate"), generatorBox));
    conversionRow->addWidget(m_outputRateCombo, 1);
    conversionRow->addSpacing(8);
    conversionRow->addWidget(m_gpuDecodeCheck);
    m_gpuDecodeCheck->setToolTip(QStringLiteral("Decode the playout file on the GPU (%1): far less CPU for HEVC / H.264 / 4K files.\n"
                                                "Files or systems the GPU cannot decode fall back to the CPU automatically.\n"
                                                "Scaling, deinterlacing and frame rate conversion stay on the CPU.").arg(Platform::gpuDecodeMethod()));
    m_outputScalingCombo->setToolTip(QStringLiteral("A file whose size or shape differs from the output standard:\n"
                                                    "Fit keeps the whole picture (black bars), Fill crops to fill the screen,\n"
                                                    "Stretch fills the screen by distorting the picture.\n"
                                                    "SD outputs use the Display Aspect Ratio setting."));
    m_outputRateCombo->setToolTip(QStringLiteral("A file whose frame rate differs from the output standard:\n"
                                                 "Nearest frame drops or repeats whole frames (sharp, judders),\n"
                                                 "Frame blend mixes neighbouring frames (smoother, softer).\n"
                                                 "Interlaced files are deinterlaced first; interlaced outputs get real fields."));
    outputDeviceLayout->addWidget(generatorBox);
    outputDeviceLayout->addStretch(1);
    // two equal columns, so the input and output pictures are the same size
    // side by side (the output column's device / generator rows would
    // otherwise make it the wider one)
    for (QGroupBox* box : {livePreviewBox, outputDeviceBox}) {
        QSizePolicy policy = box->sizePolicy();
        policy.setHorizontalPolicy(QSizePolicy::Ignored);
        policy.setHorizontalStretch(1);
        box->setSizePolicy(policy);
    }
    // the long choices (pattern names, conversion modes) must not set the
    // column width: the combos shrink, their lists still show the full names
    for (QComboBox* combo : {m_testPatternCombo, m_testAudioCombo, m_outputScalingCombo, m_outputRateCombo,
                             m_videoOutputDeviceCombo, m_relayDeviceCombo}) {
        combo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
        combo->setMinimumContentsLength(8);
    }
    // fixed lists: open wide enough for the longest name
    for (QComboBox* combo : {m_testPatternCombo, m_testAudioCombo, m_outputScalingCombo, m_outputRateCombo}) {
        combo->view()->setMinimumWidth(combo->view()->sizeHintForColumn(0) + 2 * combo->view()->frameWidth() + 8);
    }
    const int columnMinimum = qMax(livePreviewBox->minimumSizeHint().width(), outputDeviceBox->minimumSizeHint().width());
    livePreviewBox->setMinimumWidth(columnMinimum);
    outputDeviceBox->setMinimumWidth(columnMinimum);
    previewRoot->addWidget(livePreviewBox, 1);
    previewRoot->addWidget(outputDeviceBox, 1);
    // first tab, and the one the window opens on
    m_previewTab = previewTab;
    m_tabs->insertTab(0, previewTab, QStringLiteral("Video Preview"));
    m_tabs->setCurrentIndex(0);

    root->addWidget(m_tabs);

    // the settings under the tabs: one three-column grid, so the boxes of
    // every row share their edges; labels sit beside their fields (one line
    // per box) and the boxes keep tight margins
    auto* settingsGrid = new QGridLayout();
    settingsGrid->setHorizontalSpacing(8);
    settingsGrid->setVerticalSpacing(4);
    for (int column = 0; column < 3; ++column) {
        settingsGrid->setColumnStretch(column, 1);
    }
    const auto compact = [](QLayout* layout) {
        layout->setContentsMargins(8, 4, 8, 6);
        layout->setSpacing(6);
    };
    auto* dirBox = new QGroupBox(QStringLiteral("Select a recording directory"), central);
    auto* dirLayout = new QHBoxLayout(dirBox);
    m_dirEdit = makeLineEdit();
    auto* dirBrowseButton = new QPushButton(builtinIcon(QStyle::SP_DirOpenIcon), QStringLiteral("Browse..."), dirBox);
    dirBrowseButton->setProperty("cliAction", QStringLiteral("set DIR"));
    dirBrowseButton->setIconSize(QSize(20, 20));
    dirLayout->addWidget(m_dirEdit);
    dirLayout->addWidget(dirBrowseButton);
    auto* logDirBox = new QGroupBox(QStringLiteral("Select a directory for auxiliary files"), central);
    auto* logDirLayout = new QHBoxLayout(logDirBox);
    m_logDirEdit = makeLineEdit();
    auto* logDirBrowseButton = new QPushButton(builtinIcon(QStyle::SP_DirOpenIcon), QStringLiteral("Browse..."), logDirBox);
    logDirBrowseButton->setProperty("cliAction", QStringLiteral("set LOGDIR"));
    logDirBrowseButton->setIconSize(QSize(20, 20));
    logDirLayout->addWidget(m_logDirEdit);
    logDirLayout->addWidget(logDirBrowseButton);
    auto* playFileBox = new QGroupBox(QStringLiteral("Select a file to play to the output device"), central);
    auto* playFileLayout = new QHBoxLayout(playFileBox);
    m_playFileEdit = makeLineEdit();
    auto* playFileBrowseButton = new QPushButton(builtinIcon(QStyle::SP_DirOpenIcon), QStringLiteral("Browse..."), playFileBox);
    playFileBrowseButton->setProperty("cliAction", QStringLiteral("set VRECORD_PLAY_FILE"));
    playFileBrowseButton->setIconSize(QSize(20, 20));
    playFileLayout->addWidget(m_playFileEdit);
    playFileLayout->addWidget(playFileBrowseButton);
    for (QLayout* layout : {static_cast<QLayout*>(dirLayout), static_cast<QLayout*>(logDirLayout), static_cast<QLayout*>(playFileLayout)}) {
        compact(layout);
    }
    settingsGrid->addWidget(dirBox, 0, 0);
    settingsGrid->addWidget(logDirBox, 0, 1);
    settingsGrid->addWidget(playFileBox, 0, 2);
    // drag and drop: a folder (or a file - its folder is used) onto the
    // recording / auxiliary folder boxes, a media file onto the playout box or
    // straight onto the output picture
    for (QWidget* widget : std::initializer_list<QWidget*>{dirBox, m_dirEdit, dirBrowseButton}) {
        registerDropTarget(widget, m_dirEdit, true);
    }
    for (QWidget* widget : std::initializer_list<QWidget*>{logDirBox, m_logDirEdit, logDirBrowseButton}) {
        registerDropTarget(widget, m_logDirEdit, true);
    }
    for (QWidget* widget : std::initializer_list<QWidget*>{playFileBox, m_playFileEdit, playFileBrowseButton, m_outputView}) {
        registerDropTarget(widget, m_playFileEdit, false);
    }

    auto* recordEventBox = new QGroupBox(QStringLiteral("Recording event options"), central);
    auto* recordEventLayout = new QHBoxLayout(recordEventBox);
    compact(recordEventLayout);
    m_idEdit = makeLineEdit();
    m_technicianEdit = makeLineEdit();
    m_durationHoursEdit = makeLineEdit();
    m_durationMinutesEdit = makeLineEdit();
    m_durationSecondsEdit = makeLineEdit();
    recordEventLayout->addWidget(new QLabel(QStringLiteral("Name of Recording"), recordEventBox));
    recordEventLayout->addWidget(m_idEdit, 3);
    recordEventLayout->addSpacing(6);
    auto* technicianLabel = new QLabel(QStringLiteral("Digitized by"), recordEventBox);
    technicianLabel->setToolTip(QStringLiteral("Name of the person digitizing this tape"));
    m_technicianEdit->setToolTip(technicianLabel->toolTip());
    recordEventLayout->addWidget(technicianLabel);
    recordEventLayout->addWidget(m_technicianEdit, 3);
    recordEventLayout->addSpacing(6);
    recordEventLayout->addWidget(new QLabel(QStringLiteral("Recording time"), recordEventBox));
    // HH : MM : SS, each just wide enough for its digits
    const int timeFieldWidth = m_durationHoursEdit->fontMetrics().horizontalAdvance(QStringLiteral("000")) + 16;
    const QStringList timeHints{QStringLiteral("HH"), QStringLiteral("MM"), QStringLiteral("SS")};
    const QList<QLineEdit*> timeFields{m_durationHoursEdit, m_durationMinutesEdit, m_durationSecondsEdit};
    for (int i = 0; i < timeFields.size(); ++i) {
        timeFields.at(i)->setFixedWidth(timeFieldWidth);
        timeFields.at(i)->setAlignment(Qt::AlignCenter);
        timeFields.at(i)->setPlaceholderText(timeHints.at(i));
        timeFields.at(i)->setToolTip(QStringLiteral("Recording time (HH:MM:SS)"));
        if (i > 0) {
            recordEventLayout->addWidget(new QLabel(QStringLiteral(":"), recordEventBox));
        }
        recordEventLayout->addWidget(timeFields.at(i));
    }

    auto* namingBox = new QGroupBox(QStringLiteral("File naming options"), central);
    auto* namingLayout = new QHBoxLayout(namingBox);
    compact(namingLayout);
    m_prefixEdit = makeLineEdit();
    m_suffixEdit = makeLineEdit();
    m_enableSuffixCheck = makeCheckBox(QStringLiteral("Enable suffixes"));
    m_prefixEdit->setPlaceholderText(QStringLiteral("optional"));
    m_suffixEdit->setPlaceholderText(QStringLiteral("optional"));
    m_prefixEdit->setToolTip(QStringLiteral("Optional filename prefix"));
    m_suffixEdit->setToolTip(QStringLiteral("Optional filename suffix"));
    namingLayout->addWidget(new QLabel(QStringLiteral("Prefix"), namingBox));
    namingLayout->addWidget(m_prefixEdit, 1);
    namingLayout->addSpacing(6);
    namingLayout->addWidget(new QLabel(QStringLiteral("Suffix"), namingBox));
    namingLayout->addWidget(m_suffixEdit, 1);
    namingLayout->addWidget(m_enableSuffixCheck);
    settingsGrid->addWidget(recordEventBox, 1, 0, 1, 2);
    settingsGrid->addWidget(namingBox, 1, 2);

    // input mode: radio buttons in the bottom bar, beside Save Settings
    auto* inputModeBox = new QWidget(central);
    auto* inputModeLayout = new QHBoxLayout(inputModeBox);
    inputModeLayout->setContentsMargins(12, 0, 0, 0);
    inputModeLayout->setSpacing(12);
    auto* inputModeLabel = new QLabel(QStringLiteral("Input Mode"), inputModeBox);
    inputModeLabel->setToolTip(QStringLiteral("What Record / Passthrough capture: DeckLink video, DV (FireWire), audio only, a UVC / USB capture device (UVC tab) "
                                              "or an AJA card (AJA tab)"));
    inputModeLayout->addWidget(inputModeLabel);
    // (a plain pair list, not QMap::asKeyValueRange: that is Qt 6.4+, and
    // Ubuntu 22.04 / Mint 21 ship Qt 6.2)
    const QList<QPair<QString, QString>> inputModes{{QStringLiteral("0"), QStringLiteral("DeckLink")},
                                                    {QStringLiteral("1"), QStringLiteral("DV")},
                                                    {QStringLiteral("2"), QStringLiteral("Audio")},
                                                    {QStringLiteral("3"), QStringLiteral("UVC")},
                                                    {QStringLiteral("4"), QStringLiteral("AJA")}};
    for (const auto& entry : inputModes) {
        auto* radio = new QRadioButton(entry.second, inputModeBox);
        m_inputChoiceRadios.insert(entry.first, radio);
        inputModeLayout->addWidget(radio);
    }

    auto* actionBar = new QHBoxLayout();
    auto* refreshDevicesButton = new QPushButton(styleIcon(QStyle::SP_BrowserReload), QStringLiteral("Refresh Devices"), central);
    refreshDevicesButton->setProperty("cliAction", QStringLiteral("devices"));
    auto* saveButton = new QPushButton(styleIcon(QStyle::SP_DialogSaveButton), QStringLiteral("Save Settings"), central);
    saveButton->setProperty("cliAction", QStringLiteral("save"));
    auto* recordButton = new QPushButton(logoIcon(QStringLiteral("vrecord_logo.png")), QStringLiteral("Record"), central);
    recordButton->setProperty("cliAction", QStringLiteral("record"));
    m_recordButton = recordButton;
    auto* passthroughButton = new QPushButton(logoIcon(QStringLiteral("vrecord_logo_playback.png")), QStringLiteral("Passthrough"), central);
    passthroughButton->setProperty("cliAction", QStringLiteral("passthrough"));
    auto* audioButton = new QPushButton(logoIcon(QStringLiteral("vrecord_logo_audio.png")), QStringLiteral("Audio Check"), central);
    audioButton->setProperty("cliAction", QStringLiteral("audio-check"));
    auto* fileOutputButton = new QPushButton(styleIcon(QStyle::SP_MediaPlay), QStringLiteral("Play File to Output"), central);
    fileOutputButton->setProperty("cliAction", QStringLiteral("play-file"));
    auto* stopOutputButton = new QPushButton(styleIcon(QStyle::SP_MediaStop), QStringLiteral("Stop Output"), central);
    stopOutputButton->setProperty("cliAction", QStringLiteral("stop-output"));
    for (QPushButton* button : {refreshDevicesButton, saveButton, recordButton, passthroughButton,
                                audioButton, fileOutputButton, stopOutputButton}) {
        button->setIconSize(QSize(24, 24));
    }

    actionBar->addWidget(refreshDevicesButton);
    actionBar->addWidget(saveButton);
    actionBar->addWidget(inputModeBox);
    // the bar's free middle: the recording's output file, and status
    // messages in its place while they show (statusBar() stays the message
    // source; it is hidden, see below)
    m_barLabel = new QLabel(central);
    m_barLabel->setAlignment(Qt::AlignCenter);
    m_barLabel->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    m_barLabel->setMinimumWidth(80);
    m_barLabel->installEventFilter(this);   // re-elide on resize
    connect(statusBar(), &QStatusBar::messageChanged, this, [this](const QString& message) {
        m_barStatus = message;
        updateBarLabel();
    });
    actionBar->addSpacing(12);
    actionBar->addWidget(m_barLabel, 1);
    actionBar->addSpacing(12);
    actionBar->addWidget(recordButton);
    actionBar->addWidget(passthroughButton);
    actionBar->addWidget(audioButton);
    actionBar->addWidget(fileOutputButton);
    actionBar->addWidget(stopOutputButton);
    root->addLayout(settingsGrid);
    root->addLayout(actionBar);
    // buttons sit at the bottom edge: small bottom margin, no status strip
    {
        const QMargins margins = root->contentsMargins();
        root->setContentsMargins(margins.left(), margins.top(), margins.right(), 4);
    }
    statusBar()->hide();

    auto* logsTab = new QWidget(this);
    auto* logsRoot = new QVBoxLayout(logsTab);
    auto* logsSplitter = new QSplitter(Qt::Vertical, logsTab);
    auto* summaryBox = new QGroupBox(QStringLiteral("Settings Summary"), logsTab);
    auto* summaryLayout = new QVBoxLayout(summaryBox);
    m_summaryText = new QPlainTextEdit(summaryBox);
    m_summaryText->setReadOnly(true);
    summaryLayout->addWidget(m_summaryText);
    auto* validationBox = new QGroupBox(QStringLiteral("Errors && Warnings (incl. self test)"), logsTab);
    auto* validationLayout = new QVBoxLayout(validationBox);
    m_validationText = new QPlainTextEdit(validationBox);
    m_validationText->setReadOnly(true);
    validationLayout->addWidget(m_validationText);
    auto* activityBox = new QGroupBox(QStringLiteral("Activity (preview, playout, backend sessions)"), logsTab);
    auto* activityLayout = new QVBoxLayout(activityBox);
    activityLayout->addWidget(m_activityText);
    auto* notesBox = new QGroupBox(QStringLiteral("Preview / playout / test signal notes"), logsTab);
    auto* notesLayout = new QHBoxLayout(notesBox);
    notesLayout->addWidget(m_previewInfoText);
    notesLayout->addWidget(m_outputInfoText);
    logsSplitter->addWidget(activityBox);
    logsSplitter->addWidget(notesBox);
    logsSplitter->addWidget(summaryBox);
    logsSplitter->addWidget(validationBox);
    logsSplitter->setStretchFactor(0, 2);
    logsSplitter->setStretchFactor(1, 1);
    logsSplitter->setStretchFactor(2, 1);
    logsSplitter->setStretchFactor(3, 1);
    logsRoot->addWidget(logsSplitter);
    m_tabs->addTab(logsTab, QStringLiteral("Logs"));

    setCentralWidget(central);
    // drop anywhere else in the window: a folder sets the recording directory,
    // a file the playout file (the specific boxes above take precedence)
    registerDropTarget(central, nullptr, false);
    setWindowTitle(QStringLiteral("Vrecord"));

    // every tab page scrolls when the window is shorter / narrower than the
    // page needs (a 13" MacBook has ~820 points of height under the menu
    // bar; the Decklink page alone needs ~660), so the window can shrink to
    // the screen instead of running off it. Pages that fit show no bars.
    for (int i = 0; i < m_tabs->count(); ++i) {
        QWidget* page = m_tabs->widget(i);
        const QString title = m_tabs->tabText(i);
        m_tabs->removeTab(i);
        auto* scroll = new QScrollArea(m_tabs);
        scroll->setWidgetResizable(true);
        scroll->setFrameShape(QFrame::NoFrame);
        scroll->viewport()->setAutoFillBackground(false);
        page->setAutoFillBackground(false);
        scroll->setWidget(page);
        m_tabs->insertTab(i, scroll, title);
    }
    m_tabs->setCurrentIndex(0);

    // open at the preferred size, clamped to the screen's usable area minus
    // the title bar (28 points on macOS, ~31 on Windows) - every point counts
    // on a 13" MacBook, where the Video Preview page just fits
    QSize initial(1380, 920);
    if (const QScreen* screen = QGuiApplication::primaryScreen()) {
        const QRect available = screen->availableGeometry();
        initial = initial.boundedTo(QSize(available.width() - 16, available.height() - 32));
    }
    resize(initial);

    const auto updateSlots = [this] {
        updateDerivedState();
    };
    for (auto* edit : {m_idEdit, m_dirEdit, m_logDirEdit, m_playFileEdit, m_technicianEdit, m_durationHoursEdit,
                       m_durationMinutesEdit, m_durationSecondsEdit, m_prefixEdit, m_suffixEdit, m_mediaIdTypeEdit,
                       m_webVttExtraEdit}) {
        connect(edit, &QLineEdit::textChanged, this, updateSlots);
    }
    for (auto* combo : {m_deckLinkCombo, m_videoInputCombo, m_audioInputCombo, m_audioMappingCombo, m_standardCombo,
                        m_embedLogsCombo, m_containerCombo, m_videoCodecCombo, m_audioCodecCombo, m_playbackViewCombo,
                        m_playbackPassCombo, m_bitDepthCombo, m_aspectRatioCombo, m_dvDeviceCombo, m_dvContainerCombo,
                        m_audioDeviceCombo, m_audioModeCodecCombo, m_audioChannelsCombo, m_audioSampleRateCombo,
                        m_waveformScaleCombo, m_signalViewCombo, m_signalIntCombo, m_monitorAudioCombo, m_ntsc43SarCombo,
                        m_ntsc169SarCombo, m_pal43SarCombo, m_pal169SarCombo, m_themeCombo, m_videoOutputDeviceCombo, m_relayDeviceCombo,
                        m_testPatternCombo, m_testAudioCombo, m_videoOutputConnectionCombo, m_ffplayAspectCombo,
                        m_audioBitDepthCombo, m_captureChannelsCombo, m_ffv1SlicesCombo}) {
        connect(combo, &QComboBox::currentTextChanged, this, updateSlots);
    }
    for (auto* check : {m_enableSuffixCheck, m_mp4Check, m_frameMd5Check, m_timecodeVttCheck, m_qcToolsCheck,
                        m_dvOptionSCheck, m_dvOptionDCheck, m_dvOptionTCheck, m_dvOptionTcCheck, m_ccVttCheck,
                        m_ccSrtCheck, m_capToMp4Check, m_colorSafeCheck, m_invertPhase2Check, m_invertPhase4Check,
                        m_previewRelayCheck, m_testSignalOutputCheck, m_enforceAspectCheck, m_misrcLinkCheck,
                        m_uvcVbiAccessCropCheck, m_deckVbiAccessCropCheck}) {
        connect(check, &QCheckBox::toggled, this, updateSlots);
    }
    for (QCheckBox* check : std::as_const(m_misrcStopChecks)) {
        connect(check, &QCheckBox::toggled, this, updateSlots);
    }
    for (auto* radio : m_inputChoiceRadios) {
        connect(radio, &QRadioButton::toggled, this, updateSlots);
    }
    connect(m_idEdit, &QLineEdit::textChanged, this, [this] {
        if (m_populating) {
            return;
        }
        syncConfigFromUi();
        updateRecordTarget();
    });
    connect(m_prefixEdit, &QLineEdit::textChanged, this, [this] {
        if (m_populating) {
            return;
        }
        syncConfigFromUi();
        updateRecordTarget();
    });
    connect(m_suffixEdit, &QLineEdit::textChanged, this, [this] {
        if (m_populating) {
            return;
        }
        syncConfigFromUi();
        updateRecordTarget();
    });
    connect(m_enableSuffixCheck, &QCheckBox::toggled, this, [this] {
        if (m_populating) {
            return;
        }
        syncConfigFromUi();
        updateRecordTarget();
    });
    connect(m_dirEdit, &QLineEdit::textChanged, this, [this] {
        if (m_populating) {
            return;
        }
        syncConfigFromUi();
        updateRecordTarget();
    });

    connect(refreshDevicesButton, &QPushButton::clicked, this, &MainWindow::refreshDeckLinkDevices);
    connect(saveButton, &QPushButton::clicked, this, &MainWindow::saveConfig);
    connect(recordButton, &QPushButton::clicked, this, &MainWindow::startRecord);
    connect(passthroughButton, &QPushButton::clicked, this, &MainWindow::startPassthrough);
    connect(audioButton, &QPushButton::clicked, this, &MainWindow::startAudioCheck);
    connect(fileOutputButton, &QPushButton::clicked, this, &MainWindow::startFileOutput);
    connect(stopOutputButton, &QPushButton::clicked, this, &MainWindow::stopAllOutputs);
    connect(m_testSignalOutputCheck, &QCheckBox::clicked, this, &MainWindow::setTestSignalOutput);
    connect(m_themeCombo, &QComboBox::currentTextChanged, this, [this](const QString&) {
        applySelectedTheme();
    });
    connect(dirBrowseButton, &QPushButton::clicked, this, [this] {
        const QString startDir = m_dirEdit->text().trimmed().isEmpty() ? QDir::homePath() : m_dirEdit->text().trimmed();
        const QString selected = QFileDialog::getExistingDirectory(this, QStringLiteral("Select recording directory"), startDir);
        if (!selected.isEmpty()) {
            m_dirEdit->setText(QDir::toNativeSeparators(selected));
        }
    });
    connect(logDirBrowseButton, &QPushButton::clicked, this, [this] {
        QString startDir = m_logDirEdit->text().trimmed();
        if (startDir.isEmpty()) {
            startDir = m_dirEdit->text().trimmed().isEmpty() ? QDir::homePath() : m_dirEdit->text().trimmed();
        }
        const QString selected = QFileDialog::getExistingDirectory(this, QStringLiteral("Select auxiliary directory"), startDir);
        if (!selected.isEmpty()) {
            m_logDirEdit->setText(QDir::toNativeSeparators(selected));
        }
    });
    connect(playFileBrowseButton, &QPushButton::clicked, this, [this] {
        QString startPath = m_playFileEdit->text().trimmed();
        if (startPath.isEmpty()) {
            startPath = m_dirEdit->text().trimmed().isEmpty() ? QDir::homePath() : m_dirEdit->text().trimmed();
        }
        const QString selected = QFileDialog::getOpenFileName(this, QStringLiteral("Select a file to play to the output device"), startPath);
        if (!selected.isEmpty()) {
            m_playFileEdit->setText(QDir::toNativeSeparators(selected));
        }
    });
    const auto restartTestSignalIfRunning = [this] {
        if (m_testSignalOutputCheck->isChecked()) {
            setTestSignalOutput();
        }
    };
    connect(m_standardCombo, &QComboBox::activated, this, [restartTestSignalIfRunning](int) {
        restartTestSignalIfRunning();
    });
    connect(m_outputStandardCombo, &QComboBox::activated, this, [restartTestSignalIfRunning](int) {
        restartTestSignalIfRunning();
    });
    // a running playout switches conversion at the frame it is on
    const auto restartPlayoutIfRunning = [this] {
        syncConfigFromUi();
        if (!m_backend.isFileOutputActive()) {
            return;
        }
        QString errorMessage;
        if (!m_backend.restartFileOutput(outputConfig(), &errorMessage)) {
            showError(errorMessage);
        }
        updatePreviewButton();
    };
    connect(m_outputScalingCombo, &QComboBox::activated, this, [restartPlayoutIfRunning](int) {
        restartPlayoutIfRunning();
    });
    connect(m_outputRateCombo, &QComboBox::activated, this, [restartPlayoutIfRunning](int) {
        restartPlayoutIfRunning();
    });
    connect(m_gpuDecodeCheck, &QCheckBox::clicked, this, [restartPlayoutIfRunning](bool) {
        restartPlayoutIfRunning();
    });
    connect(m_outputPairCombo, &QComboBox::activated, this, [restartPlayoutIfRunning](int) {
        restartPlayoutIfRunning();
    });
    connect(m_testPatternCombo, &QComboBox::activated, this, [restartTestSignalIfRunning](int) {
        restartTestSignalIfRunning();
    });
    connect(m_testAudioCombo, &QComboBox::activated, this, [restartTestSignalIfRunning](int) {
        restartTestSignalIfRunning();
    });
    connect(m_videoOutputDeviceCombo, &QComboBox::activated, this, [this, restartTestSignalIfRunning](int) {
        updateOutputStandards();
        restartTestSignalIfRunning();
    });
    connect(m_relayDeviceCombo, &QComboBox::activated, this, [restartTestSignalIfRunning](int) {
        restartTestSignalIfRunning();
    });
    connect(m_videoOutputConnectionCombo, &QComboBox::activated, this, [this, restartTestSignalIfRunning](int) {
        applyVideoOutputConnection();
        restartTestSignalIfRunning();
    });
    // input-side selections take effect on the running preview right away
    // (ffmpeg's -video_input selects the connector, -format_code the mode)
    const auto restartPreviewIfRunning = [this] {
        // take the new choice into the config BEFORE relaunching, otherwise
        // the preview restarts with the previous settings
        updateDerivedState();
        if (m_backend.isVideoPreviewActive()) {
            m_backend.stopVideoPreview();
            startPreviewQuietly();
        }
    };
    // UVC: a new device lists its modes and takes its own audio device when
    // the system lists one (Uvc::pairedAudioDevice); any change relaunches a
    // UVC preview
    connect(m_uvcVideoCombo, &QComboBox::activated, this, [this, restartPreviewIfRunning](int) {
        QList<Uvc::Device> audio;
        for (int i = 0; i < m_uvcAudioCombo->count(); ++i) {
            if (!m_uvcAudioCombo->itemData(i).toString().isEmpty()) {
                audio.append({m_uvcAudioCombo->itemText(i), m_uvcAudioCombo->itemData(i).toString()});
            }
        }
        const QString paired = Uvc::pairedAudioDevice(m_uvcVideoCombo->currentText(), audio);
        const int pairedIndex = paired.isEmpty() ? -1 : m_uvcAudioCombo->findData(paired);
        if (pairedIndex >= 0 && pairedIndex != m_uvcAudioCombo->currentIndex()) {
            m_uvcAudioCombo->setCurrentIndex(pairedIndex);
            appendActivity(QStringLiteral("UVC audio: %1 (goes with %2)").arg(m_uvcAudioCombo->currentText(), m_uvcVideoCombo->currentText()));
        }
        // the GV-USB2 direct sends two fields a frame, the top one first
        // (the vrecord script records it so whatever the Scan says)
        if (Uvc::isGvusb2Direct(m_uvcVideoCombo->currentData().toString())) {
            setChoice(m_uvcScanCombo, Uvc::scanChoices().at(1), m_uvcScanCombo->currentText());
        }
        refreshUvcModes();
        restartPreviewIfRunning();
    });
    connect(m_uvcFormatCombo, &QComboBox::activated, this, [this, restartPreviewIfRunning](int) {
        updateUvcModeChoices();
        restartPreviewIfRunning();
    });
    connect(m_uvcSizeCombo, &QComboBox::activated, this, [this, restartPreviewIfRunning](int) {
        updateUvcModeChoices();
        restartPreviewIfRunning();
    });
    for (QComboBox* combo : {m_uvcAudioCombo, m_uvcRateCombo}) {
        connect(combo, &QComboBox::activated, this, [restartPreviewIfRunning](int) { restartPreviewIfRunning(); });
    }
    for (QComboBox* combo : {m_uvcScanCombo, m_uvcRecordCombo}) {
        connect(combo, &QComboBox::activated, this, [this](int) { updateDerivedState(); });
    }
    // the preview shows or crops the VBI rows: it opens again for it
    connect(m_uvcVbiPreviewCheck, &QCheckBox::toggled, this, [this, restartPreviewIfRunning](bool) {
        updateDerivedState();
        restartPreviewIfRunning();
    });
    // DeckLink VBI lines: a running DeckLink preview opens again with them
    for (QComboBox* combo : std::as_const(m_deckVbiLineCombos)) {
        connect(combo, &QComboBox::activated, this, [this, restartPreviewIfRunning](int) {
            updateDerivedState();
            const QRadioButton* deckRadio = m_inputChoiceRadios.value(QStringLiteral("0"));
            if (deckRadio && deckRadio->isChecked()) {
                restartPreviewIfRunning();
            }
        });
    }
    // the DeckLink VBI frame, and whether the preview shows its VBI rows: a
    // running DeckLink preview opens again for it
    for (QCheckBox* check : {m_deckVbiFrameCheck, m_deckVbiPreviewCheck}) {
        connect(check, &QCheckBox::toggled, this, [this, restartPreviewIfRunning](bool) {
            updateDerivedState();
            const QRadioButton* deckRadio = m_inputChoiceRadios.value(QStringLiteral("0"));
            if (deckRadio && deckRadio->isChecked()) {
                restartPreviewIfRunning();
            }
        });
    }
    // AJA: a new card shows its details and inputs; any AJA choice
    // relaunches the AJA preview
    const auto restartAjaPreview = [this, restartPreviewIfRunning] {
        const QRadioButton* ajaRadio = m_inputChoiceRadios.value(QStringLiteral("4"));
        if (ajaRadio && ajaRadio->isChecked()) {
            restartPreviewIfRunning();
        } else {
            updateDerivedState();
        }
    };
    connect(m_ajaCardCombo, &QComboBox::activated, this, [this, restartAjaPreview](int) {
        updateAjaChoices();
        restartAjaPreview();
    });
    for (QComboBox* combo : {m_ajaVideoInputCombo, m_ajaAudioInputCombo, m_ajaSetupCombo, m_ajaComponentCombo}) {
        connect(combo, &QComboBox::activated, this, [restartAjaPreview](int) { restartAjaPreview(); });
    }
    // switching the input (DeckLink <-> UVC) moves a running preview to it
    for (auto* radio : m_inputChoiceRadios) {
        connect(radio, &QRadioButton::toggled, this, [this, radio, restartPreviewIfRunning](bool checked) {
            if (!checked || m_populating) {
                return;
            }
            if (radio == m_inputChoiceRadios.value(QStringLiteral("3")) && !m_uvcListed) {
                refreshUvcDevices();
            }
            if (radio == m_inputChoiceRadios.value(QStringLiteral("4")) && !m_ajaListed) {
                refreshAjaDevices();
            }
            if (radio == m_inputChoiceRadios.value(QStringLiteral("2")) && !m_audioListed) {
                refreshAudioDevices();
            }
            restartPreviewIfRunning();
        });
        // also while the saved settings load: the controls under the
        // preview show for Input Mode UVC only
        connect(radio, &QRadioButton::toggled, this, [this](bool) { placeUvcControls(); });
    }
    placeUvcControls();
    // the relay is part of the preview process: toggling it (or its device /
    // the audio feeding it) relaunches the preview, starting it if needed
    const auto restartPreviewForRelay = [this] {
        updateDerivedState();
        if (m_backend.isShellRunning()) {
            return;
        }
        // while playout / the test signal owns the output the backend starts
        // the preview without the relay and adds it back when the output frees up
        m_backend.stopVideoPreview();
        startPreviewQuietly();
    };
    connect(m_previewRelayCheck, &QCheckBox::clicked, this, [this, restartPreviewForRelay](bool on) {
        // relay back on while a file is loaded: the file stops on its exact
        // frame (Play resumes there) and the relay takes the output
        if (on && m_backend.isFileOutputActive()) {
            m_backend.haltFileOutputForRelay();
            appendActivity(QStringLiteral("relay on: file halted at %1 s, press Play to resume it").arg(m_backend.fileOutputPositionSeconds(), 0, 'f', 3));
        }
        restartPreviewForRelay();
        updateTransportUi();
    });
    connect(m_relayDeviceCombo, &QComboBox::activated, this, [this, restartPreviewForRelay](int) {
        if (m_previewRelayCheck->isChecked()) {
            restartPreviewForRelay();
        }
    });
    connect(m_audioInputCombo, &QComboBox::activated, this, [this, restartPreviewIfRunning](int) {
        if (m_previewRelayCheck->isChecked()) {
            restartPreviewIfRunning();
        }
    });
    connect(m_deckLinkCombo, &QComboBox::activated, this, [this, restartPreviewIfRunning](int) {
        rebuildConnectorCombos();
        restartPreviewIfRunning();
    });
    connect(m_videoInputCombo, &QComboBox::activated, this, [restartPreviewIfRunning](int) { restartPreviewIfRunning(); });
    // Auto <-> a standard picked by hand switches the preview between
    // following the input and capturing the chosen mode
    connect(m_standardCombo, &QComboBox::activated, this, [this, restartPreviewIfRunning](int) {
        m_enforcedInputNotice.clear();
        appendActivity(standardIsAuto() ? QStringLiteral("Standard: Auto - follows the input (now %1)").arg(inputStandard())
                                        : QStringLiteral("Standard set by hand: capturing %1 whatever the input sends").arg(inputStandard()));
        updateStandardState();
        restartPreviewIfRunning();
    });
    connect(m_aspectRatioCombo, &QComboBox::activated, this, [this, restartPreviewIfRunning](int) {
        // picked by hand for an SD input: that is the SD aspect from now on
        // (an anamorphic 16:9 tape), also after an HD input and a restart
        bool known = true;
        if (!m_enforceAspectCheck->isChecked() && !activeInputHd(&known) && known) {
            QSettings().setValue(QStringLiteral("decklink/sdAspect"), m_aspectRatioCombo->currentText());
        }
        restartPreviewIfRunning();
    });
    connect(m_enforceAspectCheck, &QCheckBox::clicked, this, [this](bool on) {
        appendActivity(on ? QStringLiteral("Aspect ratio enforced: %1").arg(m_aspectRatioCombo->currentText())
                          : QStringLiteral("Aspect ratio follows the input (HD: 16/9, PAL: WSS)"));
    });
    // one bit depth, shown on the Decklink and the Audio tab
    connect(m_audioBitDepthCombo, &QComboBox::currentIndexChanged, this, [this](int index) {
        if (m_audioModeBitDepthCombo->currentIndex() != index) {
            m_audioModeBitDepthCombo->setCurrentIndex(index);
        }
    });
    connect(m_audioModeBitDepthCombo, &QComboBox::currentIndexChanged, this, [this](int index) {
        if (m_audioBitDepthCombo->currentIndex() != index) {
            m_audioBitDepthCombo->setCurrentIndex(index);
        }
    });
    connect(m_captureChannelsCombo, &QComboBox::activated, this, [restartPreviewIfRunning](int) { restartPreviewIfRunning(); });
    connect(m_monitorPairCombo, &QComboBox::activated, this, [this, restartPreviewIfRunning](int index) {
        m_previewMeter->setMonitorPair(index);
        // the relay carries this pair: relaunch it with the new mapping
        if (m_backend.isPreviewRelaying()) {
            restartPreviewIfRunning();
        } else {
            updateDerivedState();
        }
    });
    connect(m_monitorAudioCombo, &QComboBox::activated, this, [this](int) { updateDerivedState(); });
    connect(m_ffplayMonitorCheck, &QCheckBox::clicked, this, [this](bool) { updateDerivedState(); });
    connect(m_previewToggleButton, &QPushButton::clicked, this, &MainWindow::togglePreview);
    connect(m_playPauseButton, &QPushButton::clicked, this, &MainWindow::togglePlayPause);
    connect(btnBack100, &QPushButton::clicked, this, [this] { stepPlayback(-100); });
    connect(btnBack1, &QPushButton::clicked, this, [this] { stepPlayback(-1); });
    connect(btnFwd1, &QPushButton::clicked, this, [this] { stepPlayback(1); });
    connect(btnFwd100, &QPushButton::clicked, this, [this] { stepPlayback(100); });
    connect(m_seekSlider, &QSlider::sliderPressed, this, [this] { m_sliderDragging = true; });
    connect(m_seekSlider, &QSlider::sliderReleased, this, &MainWindow::seekToSlider);
    // arrow keys / groove clicks seek at once (a drag seeks on release;
    // the playback readout sets the value with signals blocked)
    connect(m_seekSlider, &QSlider::valueChanged, this, [this] {
        if (!m_sliderDragging) {
            seekToSlider();
        }
    });
    // live timecode editing: every typed digit (re)starts a short debounce,
    // then the output seeks there; Enter seeks at once and leaves the field
    connect(m_timecodeEdit, &QLineEdit::textEdited, this, [this] { m_timecodeSeekTimer->start(); });
    connect(m_timecodeSeekTimer, &QTimer::timeout, this, &MainWindow::seekToTimecodeEdit);
    connect(m_timecodeEdit, &QLineEdit::returnPressed, this, [this] {
        m_timecodeSeekTimer->stop();
        seekToTimecodeEdit();
        m_timecodeEdit->clearFocus();
    });
    connect(m_feedTimer, &QTimer::timeout, this, &MainWindow::refreshFeeds);
    m_feedTimer->start();
}

// the recording's file (the former Output Filename box): on the Record
// button's tooltip
void MainWindow::updateRecordTarget() {
    if (m_recordButton) {
        const QString file = m_config.outputFilename();
        m_recordButton->setToolTip(file.isEmpty() ? QStringLiteral("Record (enter a Name of Recording first)")
                                                  : QStringLiteral("Records to %1").arg(QDir::toNativeSeparators(file)));
    }
    updateBarLabel();
}

// the bottom bar's middle: a status message while one shows (dimmed), the
// output file otherwise; shortened in the middle to the space there is
void MainWindow::updateBarLabel() {
    if (!m_barLabel) {
        return;
    }
    const bool status = !m_barStatus.isEmpty();
    const QString file = QDir::toNativeSeparators(m_config.outputFilename());
    const QString full = status ? m_barStatus
                       : file.isEmpty() ? QStringLiteral("Output file: enter a Name of Recording")
                                        : QStringLiteral("Output file: %1").arg(file);
    QPalette palette = m_barLabel->palette();
    palette.setColor(QPalette::WindowText, QApplication::palette().color(status ? QPalette::PlaceholderText : QPalette::WindowText));
    m_barLabel->setPalette(palette);
    const QFontMetrics metrics = m_barLabel->fontMetrics();
    const int room = qMax(0, m_barLabel->width() - 4);
    QString shown = full;
    if (!status && !file.isEmpty() && metrics.horizontalAdvance(full) > room) {
        // tight: the path alone, its folders shortened so the file name stays whole
        const QString name = QFileInfo(file).fileName();
        const QString folder = file.left(file.size() - name.size());
        const int folderRoom = room - metrics.horizontalAdvance(name);
        shown = folderRoom > metrics.horizontalAdvance(QStringLiteral("C:\\...\\"))
            ? metrics.elidedText(folder, Qt::ElideMiddle, folderRoom) + name
            : metrics.elidedText(name, Qt::ElideMiddle, room);
    } else {
        shown = metrics.elidedText(full, Qt::ElideMiddle, room);
    }
    m_barLabel->setText(shown);
    m_barLabel->setToolTip(full);
}

void MainWindow::populateFromConfig() {
    m_populating = true;
    const auto done = qScopeGuard([this] {
        m_populating = false;
        m_configLoaded = true;
        updateRecordTarget();
    });
    m_idEdit->setText(m_config.value(QStringLiteral("ID")));
    m_dirEdit->setText(m_config.value(QStringLiteral("DIR")));
    m_logDirEdit->setText(m_config.value(QStringLiteral("LOGDIR")));
    m_playFileEdit->setText(m_config.value(QStringLiteral("VRECORD_PLAY_FILE")));
    m_technicianEdit->setText(m_config.value(QStringLiteral("TECHNICIAN")));
    m_durationHoursEdit->setText(m_config.value(QStringLiteral("DURATION_HOURS")));
    m_durationMinutesEdit->setText(m_config.value(QStringLiteral("DURATION_MINUTES")));
    m_durationSecondsEdit->setText(m_config.value(QStringLiteral("DURATION_SECONDS")));
    m_prefixEdit->setText(m_config.value(QStringLiteral("PREFIX")));
    m_suffixEdit->setText(m_config.value(QStringLiteral("USER_SUFFIX")));
    m_enableSuffixCheck->setChecked(m_config.value(QStringLiteral("YES_SUFFIX")) == QStringLiteral("true"));
    setRadioValue(m_config.value(QStringLiteral("DEVICE_INPUT_CHOICE"), QStringLiteral("0")));
    setChoice(m_videoInputCombo, m_config.value(QStringLiteral("VIDEO_INPUT_CHOICE")), QStringLiteral("SDI"));
    setChoice(m_audioInputCombo, m_config.value(QStringLiteral("AUDIO_INPUT_CHOICE")), QStringLiteral("SDI Embedded Audio"));
    setChoice(m_audioMappingCombo, m_config.value(QStringLiteral("AUDIO_MAPPING_CHOICE")), QStringLiteral("1 Stereo Track (From Channels 1 & 2)"));
    {
        // the config keeps a real standard for the shell; Auto is
        // STANDARD_ENFORCE_CHOICE=false, and the saved standard is where it starts
        const QString saved = m_config.value(QStringLiteral("STANDARD_CHOICE"));
        m_autoStandard = VrecordOptions::standards().contains(saved) ? saved : QStringLiteral("NTSC");
        const bool byHand = m_config.value(QStringLiteral("STANDARD_ENFORCE_CHOICE")) == QStringLiteral("true");
        setChoice(m_standardCombo, byHand ? saved : QStringLiteral("Auto"), QStringLiteral("Auto"));
        updateStandardState();
    }
    setChoice(m_embedLogsCombo, m_config.value(QStringLiteral("EMBED_LOGS_CHOICE")), QStringLiteral("Yes"));
    setChoice(m_containerCombo, m_config.value(QStringLiteral("CONTAINER_CHOICE")), QStringLiteral("Matroska"));
    setChoice(m_videoCodecCombo, m_config.value(QStringLiteral("VIDEO_CODEC_CHOICE")), QStringLiteral("FFV1 version 3"));
    setChoice(m_ffv1SlicesCombo, m_config.value(QStringLiteral("FFV1_SLICES_CHOICE")), QStringLiteral("Auto"));
    setChoice(m_audioCodecCombo, m_config.value(QStringLiteral("AUDIO_CODEC_CHOICE")), QStringLiteral("24-bit PCM"));
    setChoice(m_playbackViewCombo, m_config.value(QStringLiteral("PLAYBACKVIEW_CHOICE")), QStringLiteral("Visual"));
    setChoice(m_playbackPassCombo, m_config.value(QStringLiteral("PLAYBACKVIEW_CHOICE_PASS")), QStringLiteral("Visual"));
    setChoice(m_bitDepthCombo, m_config.value(QStringLiteral("VIDEO_BIT_DEPTH_CHOICE")), QStringLiteral("10 bit"));
    setChoice(m_aspectRatioCombo, m_config.value(QStringLiteral("ASPECT_RATIO_CHOICE")), QStringLiteral("4/3"));
    m_enforceAspectCheck->setChecked(m_config.value(QStringLiteral("ASPECT_ENFORCE_CHOICE")) == QStringLiteral("true"));
    setChoice(m_audioBitDepthCombo, m_config.value(QStringLiteral("AUDIO_BIT_DEPTH_CHOICE")), QStringLiteral("24-bit"));
    setComboValue(m_dvDeviceCombo, m_config.value(QStringLiteral("DVRESCUE_INPUT_CHOICE"), QStringLiteral("auto")));
    setChoice(m_dvContainerCombo, m_config.value(QStringLiteral("DV_CONTAINER_CHOICE")), QStringLiteral("DV"));
    {
        // the saved audio device stands until the devices are listed
        const QString audioDevice = m_config.value(QStringLiteral("AUDIO_DEV_CHOICE"));
        if (!audioDevice.isEmpty() && m_audioDeviceCombo->findData(audioDevice) < 0) {
            m_audioDeviceCombo->addItem(audioDeviceLabel(audioDevice), audioDevice);
        }
        if (!audioDevice.isEmpty()) {
            m_audioDeviceCombo->setCurrentIndex(m_audioDeviceCombo->findData(audioDevice));
        }
    }
    setChoice(m_audioModeCodecCombo, m_config.value(QStringLiteral("AUDIO_MODE_CODEC_CHOICE")), QStringLiteral("24-bit PCM"));
    setChoice(m_audioChannelsCombo, m_config.value(QStringLiteral("AUDIO_CHANNEL_CHOICE")), QStringLiteral("Stereo"));
    setChoice(m_audioSampleRateCombo, m_config.value(QStringLiteral("AUDIO_MODE_SR_CHOICE")), QStringLiteral("48 kHz"));
    setChoice(m_waveformScaleCombo, m_config.value(QStringLiteral("WAVEFORM_SCALE_CHOICE")), QStringLiteral("digital"));
    setChoice(m_signalViewCombo, m_config.value(QStringLiteral("SIGNAL_VIEW_CHOICE")), QStringLiteral("Broadcast Range"));
    setChoice(m_signalIntCombo, m_config.value(QStringLiteral("SIGNAL_INT_CHOICE")), QStringLiteral("auto"));
    setChoice(m_monitorAudioCombo, m_config.value(QStringLiteral("MONITOR_AUDIO_CHOICE")), QStringLiteral("Yes"));
    setChoice(m_captureChannelsCombo, m_config.value(QStringLiteral("DECKLINK_AUDIO_CHANNELS_CHOICE")), QStringLiteral("8"));
    setChoice(m_monitorPairCombo, m_config.value(QStringLiteral("MONITOR_PAIR_CHOICE")), QStringLiteral("1/2"));
    m_previewMeter->setMonitorPair(m_monitorPairCombo->currentIndex());
    m_ffplayMonitorCheck->setChecked(m_config.value(QStringLiteral("FFPLAY_MONITOR_CHOICE"), QStringLiteral("true")) != QStringLiteral("false"));
    m_misrcLinkCheck->setChecked(m_config.value(QStringLiteral("MISRC_STOP_LINK_CHOICE")) == QStringLiteral("true"));
    for (auto it = m_misrcStopChecks.constBegin(); it != m_misrcStopChecks.constEnd(); ++it) {
        // all but "other" are on until changed
        const QString fallback = it.key() == QLatin1String("other") ? QStringLiteral("false") : QStringLiteral("true");
        it.value()->setChecked(m_config.value(QStringLiteral("MISRC_STOP_ON_%1").arg(it.key().toUpper()), fallback) == QStringLiteral("true"));
    }
    setComboValue(m_ffplayAspectCombo, m_config.value(QStringLiteral("FFPLAY_VIEW_ASPECT_CHOICE"), QStringLiteral("16:9")));
    setChoice(m_ntsc43SarCombo, m_config.value(QStringLiteral("NTSC_43_SAR_CHOICE")), QStringLiteral("10/11"));
    setChoice(m_ntsc169SarCombo, m_config.value(QStringLiteral("NTSC_169_SAR_CHOICE")), QStringLiteral("40/33"));
    setChoice(m_pal43SarCombo, m_config.value(QStringLiteral("PAL_43_SAR_CHOICE")), QStringLiteral("12/11"));
    setChoice(m_pal169SarCombo, m_config.value(QStringLiteral("PAL_169_SAR_CHOICE")), QStringLiteral("16/11"));
    setChoice(m_themeCombo, m_config.value(QStringLiteral("THEME_CHOICE")), QStringLiteral("Dark"));
    setComboValue(m_videoOutputDeviceCombo, m_config.value(QStringLiteral("VIDEO_OUTPUT_DEVICE_CHOICE")));
    setComboValue(m_videoOutputConnectionCombo, m_config.value(QStringLiteral("VIDEO_OUTPUT_CONNECTION_CHOICE"), QStringLiteral("Auto")));
    setComboValue(m_relayDeviceCombo, m_config.value(QStringLiteral("PREVIEW_RELAY_DEV_CHOICE")));
    setComboValue(m_testPatternCombo, m_config.value(QStringLiteral("TEST_SIGNAL_PATTERN_CHOICE"), QStringLiteral("SMPTE SD Bars (75%)")));
    setComboValue(m_testAudioCombo, m_config.value(QStringLiteral("TEST_SIGNAL_AUDIO_CHOICE"), QStringLiteral("1 kHz Tone")));
    m_mp4Check->setChecked(m_config.value(QStringLiteral("MP4_CHOICE")) == QStringLiteral("true"));
    m_frameMd5Check->setChecked(m_config.value(QStringLiteral("FRAMEMD5_CHOICE")) == QStringLiteral("true"));
    m_timecodeVttCheck->setChecked(m_config.value(QStringLiteral("TIMECODEVTT_CHOICE")) == QStringLiteral("true"));
    m_qcToolsCheck->setChecked(m_config.value(QStringLiteral("QCTOOLSXML_V2_CHOICE")) == QStringLiteral("true"));
    m_dvOptionSCheck->setChecked(m_config.value(QStringLiteral("DV_RESCUE_OPTION_S")) == QStringLiteral("true"));
    m_dvOptionDCheck->setChecked(m_config.value(QStringLiteral("DV_RESCUE_OPTION_D")) == QStringLiteral("true"));
    m_dvOptionTCheck->setChecked(m_config.value(QStringLiteral("DV_RESCUE_OPTION_T")) == QStringLiteral("true"));
    m_dvOptionTcCheck->setChecked(m_config.value(QStringLiteral("DV_RESCUE_OPTION_TC")) == QStringLiteral("true"));
    m_ccVttCheck->setChecked(m_config.value(QStringLiteral("CC2VTT")) == QStringLiteral("true"));
    m_ccSrtCheck->setChecked(m_config.value(QStringLiteral("CC2SRT")) == QStringLiteral("true"));
    m_capToMp4Check->setChecked(m_config.value(QStringLiteral("CAP2MP4")) == QStringLiteral("true"));
    m_colorSafeCheck->setChecked(m_config.value(QStringLiteral("COLOR_SAFE")) == QStringLiteral("true"));
    m_invertPhase2Check->setChecked(m_config.value(QStringLiteral("INVERT_PHASE_2")) == QStringLiteral("true"));
    m_invertPhase4Check->setChecked(m_config.value(QStringLiteral("INVERT_PHASE_4")) == QStringLiteral("true"));
    m_previewRelayCheck->setChecked(m_config.value(QStringLiteral("PREVIEW_RELAY_CHOICE"), QStringLiteral("true")) == QStringLiteral("true"));
    setChoice(m_outputStandardCombo, m_config.value(QStringLiteral("OUTPUT_STANDARD_CHOICE")), QStringLiteral("Auto (match file)"));
    setChoice(m_outputScalingCombo, m_config.value(QStringLiteral("OUTPUT_SCALING_CHOICE")), PlayoutConversion::scalingChoices().first());
    setChoice(m_outputRateCombo, m_config.value(QStringLiteral("OUTPUT_RATE_CONVERSION_CHOICE")), PlayoutConversion::rateChoices().first());
    m_gpuDecodeCheck->setChecked(m_config.value(QStringLiteral("OUTPUT_GPU_DECODE_CHOICE"), QStringLiteral("true")) != QStringLiteral("false"));
    setChoice(m_outputPairCombo, m_config.value(QStringLiteral("OUTPUT_PAIR_CHOICE")), QStringLiteral("1/2"));
    // UVC: the saved devices / mode stand until the devices are listed
    {
        const auto keepDevice = [](QComboBox* combo, const QString& id, const QString& name, bool withNone) {
            if (withNone && combo->findData(QString()) < 0) {
                combo->insertItem(0, QStringLiteral("None (silent track)"), QString());
            }
            if (!id.isEmpty() && combo->findData(id) < 0) {
                combo->addItem(name.isEmpty() ? id : name, id);
            }
            combo->setCurrentIndex(qMax(0, combo->findData(id)));
        };
        keepDevice(m_uvcVideoCombo, Uvc::currentDeviceId(m_config.value(QStringLiteral("UVC_VIDEO_DEVICE"))),
                   m_config.value(QStringLiteral("UVC_VIDEO_DEVICE_NAME")), false);
        keepDevice(m_uvcAudioCombo, m_config.value(QStringLiteral("UVC_AUDIO_DEVICE")), m_config.value(QStringLiteral("UVC_AUDIO_DEVICE_NAME")), true);
        for (const auto& [combo, key] : {std::pair{m_uvcFormatCombo, QStringLiteral("UVC_FORMAT_CHOICE")},
                                         std::pair{m_uvcSizeCombo, QStringLiteral("UVC_SIZE_CHOICE")},
                                         std::pair{m_uvcRateCombo, QStringLiteral("UVC_FPS_CHOICE")}}) {
            const QString value = m_config.value(key, Uvc::kAuto);
            if (combo->findText(value) < 0) {
                combo->addItem(value);
            }
            combo->setCurrentIndex(combo->findText(value));
        }
        setChoice(m_uvcScanCombo, m_config.value(QStringLiteral("UVC_SCAN_CHOICE")), Uvc::scanChoices().first());
        setChoice(m_uvcRecordCombo, m_config.value(QStringLiteral("UVC_RECORD_CHOICE")), Uvc::recordChoices().first());
        m_uvcVbiPreviewCheck->setChecked(m_config.value(QStringLiteral("UVC_VBI_PREVIEW"), QStringLiteral("true")) == QStringLiteral("true"));
        m_uvcVbiAccessCropCheck->setChecked(m_config.value(QStringLiteral("UVC_VBI_ACCESS_CROP"), QStringLiteral("true")) == QStringLiteral("true"));
    }
    // AJA: the saved card stands until the cards are listed
    {
        const QString spec = m_config.value(QStringLiteral("AJA_DEVICE_CHOICE")).trimmed();
        if (!spec.isEmpty() && m_ajaCardCombo->findData(spec) < 0) {
            QString name = m_config.value(QStringLiteral("AJA_DEVICE_NAME")).trimmed();
            if (name.isEmpty()) {
                name = spec;
            }
            m_ajaCardCombo->addItem(m_ajaListed ? QStringLiteral("%1 (not connected)").arg(name) : name, spec);
        }
        // no saved card: the first one listed, as refreshAjaDevices() picks
        const int index = m_ajaCardCombo->findData(spec);
        m_ajaCardCombo->setCurrentIndex(index >= 0 ? index : 0);
        setChoice(m_ajaVideoInputCombo, m_config.value(QStringLiteral("AJA_VIDEO_INPUT_CHOICE")), QStringLiteral("SDI 1"));
        setChoice(m_ajaAudioInputCombo, m_config.value(QStringLiteral("AJA_AUDIO_INPUT_CHOICE")), QStringLiteral("Auto"));
        setChoice(m_ajaSetupCombo, m_config.value(QStringLiteral("AJA_NTSC_SETUP_CHOICE")), QStringLiteral("7.5 IRE (US)"));
        setChoice(m_ajaComponentCombo, m_config.value(QStringLiteral("AJA_COMPONENT_LEVELS_CHOICE")), QStringLiteral("SMPTE"));
        updateAjaChoices();
    }
    // the test signal is not restarted on launch (as in the GTK frontend), so
    // the tick starts clear: it shows what the card is doing, not last session
    m_testSignalOutputCheck->setChecked(false);
    m_mediaIdTypeEdit->setText(m_config.value(QStringLiteral("MEDIA_ID_TYPE")));
    m_webVttExtraEdit->setText(m_config.value(QStringLiteral("WEBVTT_EXTRA")));
    for (int i = 0; i < m_deckVbiLineCombos.size(); ++i) {
        setChoice(m_deckVbiLineCombos.at(i), m_config.value(QStringLiteral("DECKLINK_VBI_LINE_%1").arg(i + 1)), QStringLiteral("Off"));
    }
    m_deckVbiFrameCheck->setChecked(m_config.value(QStringLiteral("DECKLINK_VBI_FRAME")) == QStringLiteral("true"));
    m_deckVbiPreviewCheck->setChecked(m_config.value(QStringLiteral("DECKLINK_VBI_PREVIEW"), QStringLiteral("true")) == QStringLiteral("true"));
    m_deckVbiAccessCropCheck->setChecked(m_config.value(QStringLiteral("DECKLINK_VBI_ACCESS_CROP"), QStringLiteral("true")) == QStringLiteral("true"));
}

void MainWindow::syncConfigFromUi() {
    if (!m_configLoaded) {
        return;
    }
    m_config.setValue(QStringLiteral("ID"), m_idEdit->text().trimmed());
    m_config.setValue(QStringLiteral("DIR"), m_dirEdit->text().trimmed());
    for (int i = 0; i < m_deckVbiLineCombos.size(); ++i) {
        m_config.setValue(QStringLiteral("DECKLINK_VBI_LINE_%1").arg(i + 1), m_deckVbiLineCombos.at(i)->currentText());
    }
    const auto onOff = [](const QCheckBox* check) { return check->isChecked() ? QStringLiteral("true") : QStringLiteral("false"); };
    m_config.setValue(QStringLiteral("DECKLINK_VBI_FRAME"), onOff(m_deckVbiFrameCheck));
    m_config.setValue(QStringLiteral("DECKLINK_VBI_PREVIEW"), onOff(m_deckVbiPreviewCheck));
    m_config.setValue(QStringLiteral("DECKLINK_VBI_ACCESS_CROP"), onOff(m_deckVbiAccessCropCheck));
    m_config.setValue(QStringLiteral("LOGDIR"), m_logDirEdit->text().trimmed());
    m_config.setValue(QStringLiteral("VRECORD_PLAY_FILE"), m_playFileEdit->text().trimmed());
    m_config.setValue(QStringLiteral("TECHNICIAN"), m_technicianEdit->text().trimmed());
    m_config.setValue(QStringLiteral("DURATION_HOURS"), m_durationHoursEdit->text().trimmed());
    m_config.setValue(QStringLiteral("DURATION_MINUTES"), m_durationMinutesEdit->text().trimmed());
    m_config.setValue(QStringLiteral("DURATION_SECONDS"), m_durationSecondsEdit->text().trimmed());
    m_config.setValue(QStringLiteral("PREFIX"), m_prefixEdit->text().trimmed());
    m_config.setValue(QStringLiteral("USER_SUFFIX"), m_suffixEdit->text().trimmed());
    m_config.setValue(QStringLiteral("YES_SUFFIX"), m_enableSuffixCheck->isChecked() ? QStringLiteral("true") : QStringLiteral("false"));
    m_config.setValue(QStringLiteral("DEVICE_INPUT_CHOICE"), currentRadioValue());
    m_config.setValue(QStringLiteral("DECKLINK_INPUT_CHOICE"), m_deckLinkCombo->currentData().toString());
    m_config.setValue(QStringLiteral("VIDEO_INPUT_CHOICE"), m_videoInputCombo->currentText());
    m_config.setValue(QStringLiteral("AUDIO_INPUT_CHOICE"), m_audioInputCombo->currentText());
    m_config.setValue(QStringLiteral("AUDIO_MAPPING_CHOICE"), m_audioMappingCombo->currentText());
    m_config.setValue(QStringLiteral("STANDARD_CHOICE"), inputStandard());
    m_config.setValue(QStringLiteral("VIDEO_OUTPUT_CONNECTION_CHOICE"), m_videoOutputConnectionCombo->currentText());
    m_config.setValue(QStringLiteral("EMBED_LOGS_CHOICE"), m_embedLogsCombo->currentText());
    m_config.setValue(QStringLiteral("CONTAINER_CHOICE"), choiceValue(m_containerCombo));
    m_config.setValue(QStringLiteral("VIDEO_CODEC_CHOICE"), m_videoCodecCombo->currentText());
    m_config.setValue(QStringLiteral("FFV1_SLICES_CHOICE"), m_ffv1SlicesCombo->currentText());
    m_config.setValue(QStringLiteral("AUDIO_CODEC_CHOICE"), choiceValue(m_audioCodecCombo));
    m_config.setValue(QStringLiteral("AUDIO_BIT_DEPTH_CHOICE"), m_audioBitDepthCombo->currentText());
    m_config.setValue(QStringLiteral("PLAYBACKVIEW_CHOICE"), m_playbackViewCombo->currentText());
    m_config.setValue(QStringLiteral("PLAYBACKVIEW_CHOICE_PASS"), m_playbackPassCombo->currentText());
    m_config.setValue(QStringLiteral("VIDEO_BIT_DEPTH_CHOICE"), m_bitDepthCombo->currentText());
    m_config.setValue(QStringLiteral("ASPECT_RATIO_CHOICE"), m_aspectRatioCombo->currentText());
    m_config.setValue(QStringLiteral("STANDARD_ENFORCE_CHOICE"), standardIsAuto() ? QStringLiteral("false") : QStringLiteral("true"));
    m_config.setValue(QStringLiteral("ASPECT_ENFORCE_CHOICE"), m_enforceAspectCheck->isChecked() ? QStringLiteral("true") : QStringLiteral("false"));
    m_config.setValue(QStringLiteral("DVRESCUE_INPUT_CHOICE"), m_dvDeviceCombo->currentText());
    m_config.setValue(QStringLiteral("DV_CONTAINER_CHOICE"), choiceValue(m_dvContainerCombo));
    m_config.setValue(QStringLiteral("AUDIO_DEV_CHOICE"), m_audioDeviceCombo->currentData().toString());
    m_config.setValue(QStringLiteral("AUDIO_MODE_CODEC_CHOICE"), choiceValue(m_audioModeCodecCombo));
    m_config.setValue(QStringLiteral("AUDIO_CHANNEL_CHOICE"), m_audioChannelsCombo->currentText());
    m_config.setValue(QStringLiteral("AUDIO_MODE_SR_CHOICE"), m_audioSampleRateCombo->currentText());
    m_config.setValue(QStringLiteral("WAVEFORM_SCALE_CHOICE"), m_waveformScaleCombo->currentText());
    m_config.setValue(QStringLiteral("SIGNAL_VIEW_CHOICE"), m_signalViewCombo->currentText());
    m_config.setValue(QStringLiteral("SIGNAL_INT_CHOICE"), m_signalIntCombo->currentText());
    m_config.setValue(QStringLiteral("MONITOR_AUDIO_CHOICE"), m_monitorAudioCombo->currentText());
    m_config.setValue(QStringLiteral("DECKLINK_AUDIO_CHANNELS_CHOICE"), m_captureChannelsCombo->currentText());
    m_config.setValue(QStringLiteral("MONITOR_PAIR_CHOICE"), m_monitorPairCombo->currentText());
    m_config.setValue(QStringLiteral("FFPLAY_MONITOR_CHOICE"), m_ffplayMonitorCheck->isChecked() ? QStringLiteral("true") : QStringLiteral("false"));
    m_config.setValue(QStringLiteral("MISRC_STOP_LINK_CHOICE"), m_misrcLinkCheck->isChecked() ? QStringLiteral("true") : QStringLiteral("false"));
    for (auto it = m_misrcStopChecks.constBegin(); it != m_misrcStopChecks.constEnd(); ++it) {
        m_config.setValue(QStringLiteral("MISRC_STOP_ON_%1").arg(it.key().toUpper()),
                          it.value()->isChecked() ? QStringLiteral("true") : QStringLiteral("false"));
    }
    m_config.setValue(QStringLiteral("FFPLAY_VIEW_ASPECT_CHOICE"), m_ffplayAspectCombo->currentText());
    m_config.setValue(QStringLiteral("NTSC_43_SAR_CHOICE"), m_ntsc43SarCombo->currentText());
    m_config.setValue(QStringLiteral("NTSC_169_SAR_CHOICE"), m_ntsc169SarCombo->currentText());
    m_config.setValue(QStringLiteral("PAL_43_SAR_CHOICE"), m_pal43SarCombo->currentText());
    m_config.setValue(QStringLiteral("PAL_169_SAR_CHOICE"), m_pal169SarCombo->currentText());
    m_config.setValue(QStringLiteral("THEME_CHOICE"), m_themeCombo->currentText());
    m_config.setValue(QStringLiteral("VIDEO_OUTPUT_DEVICE_CHOICE"), m_videoOutputDeviceCombo->currentData().toString());
    m_config.setValue(QStringLiteral("PREVIEW_RELAY_DEV_CHOICE"), m_relayDeviceCombo->currentData().toString());
    m_config.setValue(QStringLiteral("TEST_SIGNAL_PATTERN_CHOICE"), m_testPatternCombo->currentText());
    m_config.setValue(QStringLiteral("TEST_SIGNAL_AUDIO_CHOICE"), m_testAudioCombo->currentText());
    m_config.setValue(QStringLiteral("MP4_CHOICE"), m_mp4Check->isChecked() ? QStringLiteral("true") : QStringLiteral("false"));
    m_config.setValue(QStringLiteral("FRAMEMD5_CHOICE"), m_frameMd5Check->isChecked() ? QStringLiteral("true") : QStringLiteral("false"));
    m_config.setValue(QStringLiteral("TIMECODEVTT_CHOICE"), m_timecodeVttCheck->isChecked() ? QStringLiteral("true") : QStringLiteral("false"));
    m_config.setValue(QStringLiteral("QCTOOLSXML_V2_CHOICE"), m_qcToolsCheck->isChecked() ? QStringLiteral("true") : QStringLiteral("false"));
    m_config.setValue(QStringLiteral("DV_RESCUE_OPTION_S"), m_dvOptionSCheck->isChecked() ? QStringLiteral("true") : QStringLiteral("false"));
    m_config.setValue(QStringLiteral("DV_RESCUE_OPTION_D"), m_dvOptionDCheck->isChecked() ? QStringLiteral("true") : QStringLiteral("false"));
    m_config.setValue(QStringLiteral("DV_RESCUE_OPTION_T"), m_dvOptionTCheck->isChecked() ? QStringLiteral("true") : QStringLiteral("false"));
    m_config.setValue(QStringLiteral("DV_RESCUE_OPTION_TC"), m_dvOptionTcCheck->isChecked() ? QStringLiteral("true") : QStringLiteral("false"));
    m_config.setValue(QStringLiteral("CC2VTT"), m_ccVttCheck->isChecked() ? QStringLiteral("true") : QStringLiteral("false"));
    m_config.setValue(QStringLiteral("CC2SRT"), m_ccSrtCheck->isChecked() ? QStringLiteral("true") : QStringLiteral("false"));
    m_config.setValue(QStringLiteral("CAP2MP4"), m_capToMp4Check->isChecked() ? QStringLiteral("true") : QStringLiteral("false"));
    m_config.setValue(QStringLiteral("COLOR_SAFE"), m_colorSafeCheck->isChecked() ? QStringLiteral("true") : QStringLiteral("false"));
    m_config.setValue(QStringLiteral("INVERT_PHASE_2"), m_invertPhase2Check->isChecked() ? QStringLiteral("true") : QStringLiteral("false"));
    m_config.setValue(QStringLiteral("INVERT_PHASE_4"), m_invertPhase4Check->isChecked() ? QStringLiteral("true") : QStringLiteral("false"));
    m_config.setValue(QStringLiteral("PREVIEW_RELAY_CHOICE"), m_previewRelayCheck->isChecked() ? QStringLiteral("true") : QStringLiteral("false"));
    m_config.setValue(QStringLiteral("OUTPUT_STANDARD_CHOICE"), m_outputStandardCombo->currentText());
    m_config.setValue(QStringLiteral("OUTPUT_SCALING_CHOICE"), m_outputScalingCombo->currentText());
    m_config.setValue(QStringLiteral("OUTPUT_RATE_CONVERSION_CHOICE"), m_outputRateCombo->currentText());
    m_config.setValue(QStringLiteral("OUTPUT_GPU_DECODE_CHOICE"), m_gpuDecodeCheck->isChecked() ? QStringLiteral("true") : QStringLiteral("false"));
    m_config.setValue(QStringLiteral("OUTPUT_PAIR_CHOICE"), m_outputPairCombo->currentText());
    if (m_uvcVideoCombo) {
        const auto deviceName = [](QComboBox* combo) {
            QString name = combo->currentText();
            name.remove(QStringLiteral(" (not connected)"));
            return combo->currentData().toString().isEmpty() ? QString() : name;
        };
        m_config.setValue(QStringLiteral("UVC_VIDEO_DEVICE"), m_uvcVideoCombo->currentData().toString());
        m_config.setValue(QStringLiteral("UVC_VIDEO_DEVICE_NAME"), deviceName(m_uvcVideoCombo));
        m_config.setValue(QStringLiteral("UVC_AUDIO_DEVICE"), m_uvcAudioCombo->currentData().toString());
        m_config.setValue(QStringLiteral("UVC_AUDIO_DEVICE_NAME"), deviceName(m_uvcAudioCombo));
        m_config.setValue(QStringLiteral("UVC_FORMAT_CHOICE"), m_uvcFormatCombo->currentText());
        m_config.setValue(QStringLiteral("UVC_SIZE_CHOICE"), m_uvcSizeCombo->currentText());
        m_config.setValue(QStringLiteral("UVC_FPS_CHOICE"), m_uvcRateCombo->currentText());
        m_config.setValue(QStringLiteral("UVC_SCAN_CHOICE"), m_uvcScanCombo->currentText());
        m_config.setValue(QStringLiteral("UVC_RECORD_CHOICE"), m_uvcRecordCombo->currentText());
        m_config.setValue(QStringLiteral("UVC_VBI_PREVIEW"), m_uvcVbiPreviewCheck->isChecked() ? QStringLiteral("true") : QStringLiteral("false"));
        m_config.setValue(QStringLiteral("UVC_VBI_ACCESS_CROP"), m_uvcVbiAccessCropCheck->isChecked() ? QStringLiteral("true") : QStringLiteral("false"));
    }
    if (m_ajaCardCombo) {
        const QString spec = m_ajaCardCombo->currentData().toString();
        QString name = m_ajaCardCombo->currentText();
        name.remove(QStringLiteral(" (not connected)"));
        m_config.setValue(QStringLiteral("AJA_DEVICE_CHOICE"), spec);
        m_config.setValue(QStringLiteral("AJA_DEVICE_NAME"), spec.isEmpty() ? QString() : name);
        m_config.setValue(QStringLiteral("AJA_VIDEO_INPUT_CHOICE"), m_ajaVideoInputCombo->currentText());
        m_config.setValue(QStringLiteral("AJA_AUDIO_INPUT_CHOICE"), m_ajaAudioInputCombo->currentText());
        m_config.setValue(QStringLiteral("AJA_NTSC_SETUP_CHOICE"), m_ajaSetupCombo->currentText());
        m_config.setValue(QStringLiteral("AJA_COMPONENT_LEVELS_CHOICE"), m_ajaComponentCombo->currentText());
    }
    // the shell's own file playback reads FILEPLAY_AUTO_CHOICE: Auto = native
    m_config.setValue(QStringLiteral("FILEPLAY_AUTO_CHOICE"), m_outputStandardCombo->currentIndex() == 0 ? QStringLiteral("true") : QStringLiteral("false"));
    m_config.setValue(QStringLiteral("TEST_SIGNAL_OUTPUT_CHOICE"), m_testSignalOutputCheck->isChecked() ? QStringLiteral("true") : QStringLiteral("false"));
    m_config.setValue(QStringLiteral("MEDIA_ID_TYPE"), m_mediaIdTypeEdit->text().trimmed());
    m_config.setValue(QStringLiteral("WEBVTT_EXTRA"), m_webVttExtraEdit->text().trimmed());
}

void MainWindow::populateDeckLinkCombo(const QVector<DeckLinkDeviceInfo>& devices, const QString& selectedValue) {
    m_deckLinkCombo->clear();
    m_videoOutputDeviceCombo->clear();
    m_relayDeviceCombo->clear();
    for (const auto& device : devices) {
        // the value is the name ffmpeg's decklink device opens (display name)
        m_deckLinkCombo->addItem(device.displayName, device.ffmpegName);
        m_videoOutputDeviceCombo->addItem(device.displayName, device.ffmpegName);
        m_relayDeviceCombo->addItem(device.displayName, device.ffmpegName);
    }
    // configs from older builds stored the model name
    const auto findDevice = [&devices](QComboBox* combo, const QString& value) {
        int index = combo->findData(value);
        if (index < 0) {
            for (int i = 0; i < devices.size(); ++i) {
                if (devices.at(i).modelName == value) {
                    index = i;
                    break;
                }
            }
        }
        return index;
    };
    const int idx = findDevice(m_deckLinkCombo, selectedValue);
    if (idx >= 0) {
        m_deckLinkCombo->setCurrentIndex(idx);
    } else if (!devices.isEmpty()) {
        m_deckLinkCombo->setCurrentIndex(0);
    }
    const int outputIdx = findDevice(m_videoOutputDeviceCombo, m_config.value(QStringLiteral("VIDEO_OUTPUT_DEVICE_CHOICE")));
    if (outputIdx >= 0) {
        m_videoOutputDeviceCombo->setCurrentIndex(outputIdx);
    } else if (!devices.isEmpty()) {
        m_videoOutputDeviceCombo->setCurrentIndex(0);
    }
    const int relayIdx = findDevice(m_relayDeviceCombo, m_config.value(QStringLiteral("PREVIEW_RELAY_DEV_CHOICE")));
    if (relayIdx >= 0) {
        m_relayDeviceCombo->setCurrentIndex(relayIdx);
    } else if (!devices.isEmpty()) {
        m_relayDeviceCombo->setCurrentIndex(0);
    }
    m_outputModeCache.clear();   // a refresh may have found other hardware
    m_inputModeCache.clear();
    rebuildConnectorCombos();
    updateOutputStandards();
}

void MainWindow::updateOutputStandards() {
    const QString device = m_videoOutputDeviceCombo->currentData().toString();
    QStringList modes;
    if (!device.isEmpty()) {
        auto cached = m_outputModeCache.find(device);
        if (cached == m_outputModeCache.end()) {
            cached = m_outputModeCache.insert(device, DeckLinkDiscovery::outputModeCodes(device));
        }
        modes = cached.value();
    }
    // no mode list (no card, driver query failed): offer every standard
    QStringList items{QStringLiteral("Auto (match file)")};
    for (const QString& standard : VrecordOptions::standards()) {
        const VideoMode mode = VideoModes::forStandard(standard);
        if (modes.isEmpty() || !mode.isValid() || modes.contains(mode.formatCode)) {
            items << standard;
        }
    }
    QStringList current;
    for (int i = 0; i < m_outputStandardCombo->count(); ++i) {
        current << m_outputStandardCombo->itemText(i);
    }
    if (current == items) {
        return;
    }
    // the saved choice survives a device switch where it is supported;
    // otherwise Auto (the playout would have to fall back anyway)
    const QString selected = m_outputStandardCombo->count() > 0 ? m_outputStandardCombo->currentText()
                                                                : m_config.value(QStringLiteral("OUTPUT_STANDARD_CHOICE"));
    const QSignalBlocker blocker(m_outputStandardCombo);
    m_outputStandardCombo->clear();
    m_outputStandardCombo->addItems(items);
    const int index = m_outputStandardCombo->findText(selected);
    m_outputStandardCombo->setCurrentIndex(index >= 0 ? index : 0);
}

void MainWindow::rebuildConnectorCombos() {
    // the input, output and audio selectors offer what the selected card
    // has (BMDDeckLinkVideoInput/VideoOutput/AudioInputConnections), and the
    // Standard the modes it can capture. Without a card there is nothing to
    // go by, so every choice the shell knows stays on offer.
    const QString selectedDevice = m_deckLinkCombo->currentData().toString();
    qint64 inputMask = 0;
    qint64 outputMask = 0;
    qint64 audioMask = 0;
    bool haveDevice = false;
    for (const auto& device : m_devices) {
        if (device.ffmpegName == selectedDevice) {
            inputMask = device.videoInputConnections;
            outputMask = device.videoOutputConnections;
            audioMask = device.audioInputConnections;
            haveDevice = true;
            break;
        }
    }
    // a saved choice the card does not have is replaced by one it has
    const auto offer = [this, &selectedDevice](QComboBox* combo, const QString& what, QStringList names,
                                               const QStringList& all, const QString& saved) {
        if (names.isEmpty()) {
            names = all;
        }
        const QString current = combo->currentText().isEmpty() ? saved : combo->currentText();
        {
            const QSignalBlocker blocker(combo);
            combo->clear();
            combo->addItems(names);
            const int index = combo->findText(current);
            combo->setCurrentIndex(index >= 0 ? index : 0);
        }
        if (combo->currentText() != current && !current.isEmpty()) {
            appendActivity(QStringLiteral("%1 \"%2\" is not on %3: using %4").arg(what, current, selectedDevice, combo->currentText()));
        }
    };

    // input connectors in the shell's spelling (optical SDI is selected
    // through the plain SDI input there)
    QStringList inputNames;
    for (const QString& name : DeckLinkDiscovery::connectionNamesFromMask(inputMask)) {
        const QString shellName = name == QStringLiteral("Optical SDI") ? QStringLiteral("SDI") : name;
        if (VrecordOptions::videoInputs().contains(shellName) && !inputNames.contains(shellName)) {
            inputNames << shellName;
        }
    }
    offer(m_videoInputCombo, QStringLiteral("Video Input"), inputNames, VrecordOptions::videoInputs(),
          m_config.value(QStringLiteral("VIDEO_INPUT_CHOICE")));
    offer(m_audioInputCombo, QStringLiteral("Audio Input"), DeckLinkDiscovery::audioInputNamesFromMask(audioMask),
          VrecordOptions::audioInputs(), m_config.value(QStringLiteral("AUDIO_INPUT_CHOICE")));

    // Standard: Auto, then the modes the card can capture
    QStringList modes;
    if (haveDevice) {
        auto cached = m_inputModeCache.find(selectedDevice);
        if (cached == m_inputModeCache.end()) {
            cached = m_inputModeCache.insert(selectedDevice, DeckLinkDiscovery::inputModeCodes(selectedDevice));
        }
        modes = cached.value();
    }
    QStringList standards;
    for (const QString& standard : VrecordOptions::standards()) {
        const VideoMode mode = VideoModes::forStandard(standard);
        if (modes.isEmpty() || !mode.isValid() || modes.contains(mode.formatCode)) {
            standards << standard;
        }
    }
    offer(m_standardCombo, QStringLiteral("Standard"), QStringList{QStringLiteral("Auto")} + standards,
          QStringList{QStringLiteral("Auto")} + VrecordOptions::standards(), QStringLiteral("Auto"));
    updateStandardState();
    updateDerivedState();   // the combos were filled with their signals blocked

    // output connectors: Auto always allowed, hardware list otherwise
    const QString currentOutput = m_videoOutputConnectionCombo->count() > 0 && !m_populating
        ? m_videoOutputConnectionCombo->currentText()
        : m_config.value(QStringLiteral("VIDEO_OUTPUT_CONNECTION_CHOICE"), QStringLiteral("Auto"));
    m_videoOutputConnectionCombo->clear();
    m_videoOutputConnectionCombo->addItem(QStringLiteral("Auto"));
    const QStringList outputNames = DeckLinkDiscovery::connectionNamesFromMask(outputMask);
    for (const QString& name : outputNames) {
        m_videoOutputConnectionCombo->addItem(name);
    }
    const int outputIndex = m_videoOutputConnectionCombo->findText(currentOutput);
    m_videoOutputConnectionCombo->setCurrentIndex(outputIndex >= 0 ? outputIndex : 0);
}

void MainWindow::closeEvent(QCloseEvent* event) {
    const bool recording = m_backend.isShellRunning() && m_backend.shellMode() == QStringLiteral("record");
    if (m_backend.isShellRunning() && s_cliMode) {
        if (recording && m_recordStopReason.isEmpty()) {
            m_recordStopReason = QStringLiteral("exit");
        }
        m_backend.stopShell();
    } else if (m_backend.isShellRunning()) {
        // the session is a child of this window: closing it would cut the
        // recording off mid-file
        const auto answer = QMessageBox::question(this, QStringLiteral("Vrecord"),
                                                  QStringLiteral("A %1 session is still running. Stop it and quit?").arg(m_backend.shellMode()));
        if (answer != QMessageBox::Yes) {
            event->ignore();
            return;
        }
        if (recording && m_recordStopReason.isEmpty()) {
            m_recordStopReason = QStringLiteral("exit");
        }
        m_backend.stopShell();
    }
    // the window is going: tell MISRC GUI now, while the link is still up
    if (recording) {
        announceRecordStop(m_recordStopReason.isEmpty() ? QStringLiteral("exit") : m_recordStopReason, 500);
    }
    // persist the current selections (recording/auxiliary directories, playout
    // file, connector choices) so they are waiting at the next launch
    syncConfigFromUi();
    m_backend.saveConfig(m_config);
    m_backend.stopVideoPreview();
    QString ignored;
    m_backend.stopAllOutputs(m_config, &ignored);
    // a verified update installs once this process has exited (the helper
    // waits for it); it restarts vrecord only for "Install and restart"
    if (m_updates && m_updates->isReady() && (m_installUpdateOnExit || m_restartAfterUpdate)) {
        QString updateError;
        if (!m_updates->launchInstall(QCoreApplication::applicationPid(), m_restartAfterUpdate, &updateError)) {
            QMessageBox::warning(this, QStringLiteral("vrecord update"), updateError);
        }
    }
    QMainWindow::closeEvent(event);
}

void MainWindow::refreshDeckLinkDevices() {
    QString errorMessage;
    m_devices = DeckLinkDiscovery::enumerateDevices(&errorMessage);
    populateDeckLinkCombo(m_devices, m_config.value(QStringLiteral("DECKLINK_INPUT_CHOICE")));
    if (!errorMessage.isEmpty() && m_devices.isEmpty()
        && m_config.value(QStringLiteral("DEVICE_INPUT_CHOICE")) != QStringLiteral("3")
        && m_config.value(QStringLiteral("DEVICE_INPUT_CHOICE")) != QStringLiteral("4")) {
        showError(errorMessage);
    }
    if (m_uvcListed) {
        refreshUvcDevices();
    }
    if (m_ajaListed) {
        refreshAjaDevices();
    }
    if (m_audioListed) {
        refreshAudioDevices();   // the Blackmagic entry follows the cards
    }
    updateDerivedState();
}

// the system's audio capture devices into the Audio tab - the listing the UVC
// tab uses (DirectShow, AVFoundation, ALSA ids such as hw:CARD=X,DEV=0) -
// and the DeckLink card's own audio. The chosen device stays selected, and a
// saved device that is not connected stays listed (marked)
void MainWindow::refreshAudioDevices() {
    if (!m_audioDeviceCombo) {
        return;
    }
    QList<Uvc::Device> audio;
    QString errorMessage;
    if (!BackendController::testMode() && !m_backend.listUvcDevices(nullptr, &audio, &errorMessage)) {
        appendActivity(QStringLiteral("Audio devices: %1").arg(errorMessage));
    }
    m_audioListed = true;
    QString chosen = m_audioDeviceCombo->currentData().toString();
    if (chosen.isEmpty()) {
        chosen = m_config.value(QStringLiteral("AUDIO_DEV_CHOICE"));
    }
    {
        QSignalBlocker block(m_audioDeviceCombo);
        m_audioDeviceCombo->clear();
        for (const Uvc::Device& device : audio) {
            m_audioDeviceCombo->addItem(device.name, device.id);
        }
        if (!m_devices.isEmpty() || chosen == kAudioCard) {
            m_audioDeviceCombo->addItem(audioDeviceLabel(kAudioCard), kAudioCard);
        }
        if (!chosen.isEmpty() && m_audioDeviceCombo->findData(chosen) < 0) {
            m_audioDeviceCombo->addItem(QStringLiteral("%1 (not connected)").arg(chosen), chosen);
        }
        const int index = m_audioDeviceCombo->findData(chosen);
        m_audioDeviceCombo->setCurrentIndex(index >= 0 ? index : 0);
    }
    appendActivity(QStringLiteral("Audio devices (%1): %2").arg(audioApiName()).arg(audio.size()));
    updateDerivedState();
}

// the system's capture devices into the UVC combos; the chosen ones stay
// selected, and a saved device that is not connected stays listed (marked)
void MainWindow::refreshUvcDevices() {
    if (!m_uvcVideoCombo) {
        return;
    }
    QList<Uvc::Device> video;
    QList<Uvc::Device> audio;
    QString errorMessage;
    if (!BackendController::testMode() && !m_backend.listUvcDevices(&video, &audio, &errorMessage)) {
        appendActivity(QStringLiteral("UVC devices: %1").arg(errorMessage));
    }
    m_uvcListed = true;
    const QString videoId = Uvc::currentDeviceId(m_config.value(QStringLiteral("UVC_VIDEO_DEVICE")));
    const QString audioId = m_config.value(QStringLiteral("UVC_AUDIO_DEVICE"));
    const auto fill = [](QComboBox* combo, const QList<Uvc::Device>& devices, const QString& chosen, const QString& chosenName, bool withNone) {
        QSignalBlocker block(combo);
        combo->clear();
        if (withNone) {
            combo->addItem(QStringLiteral("None (silent track)"), QString());
        }
        for (const Uvc::Device& device : devices) {
            combo->addItem(device.name, device.id);
        }
        if (!chosen.isEmpty() && combo->findData(chosen) < 0) {
            combo->addItem(QStringLiteral("%1 (not connected)").arg(chosenName.isEmpty() ? chosen : chosenName), chosen);
        }
        const int index = combo->findData(chosen);
        combo->setCurrentIndex(index >= 0 ? index : 0);
    };
    fill(m_uvcVideoCombo, video, videoId, m_config.value(QStringLiteral("UVC_VIDEO_DEVICE_NAME")), false);
    fill(m_uvcAudioCombo, audio, audioId, m_config.value(QStringLiteral("UVC_AUDIO_DEVICE_NAME")), true);
    appendActivity(QStringLiteral("UVC devices (%1): %2 video, %3 audio").arg(Uvc::apiName(Uvc::currentApi())).arg(video.size()).arg(audio.size()));
    m_uvcModesDevice.clear();
    refreshUvcModes();
    updateDerivedState();
}

// the AJA cards vrecord-aja sees into the AJA tab; the chosen one stays
// selected, and a saved card that is not connected stays listed (marked)
void MainWindow::refreshAjaDevices() {
    if (!m_ajaCardCombo) {
        return;
    }
    QList<Aja::Card> cards;
    QString sdk;
    QString errorMessage;
    const bool listed = BackendController::testMode() || m_backend.listAjaCards(&cards, &sdk, &errorMessage);
    if (!listed) {
        appendActivity(QStringLiteral("AJA cards: %1").arg(errorMessage));
    }
    m_ajaListed = true;
    m_ajaCards = cards;
    const QString chosen = m_config.value(QStringLiteral("AJA_DEVICE_CHOICE")).trimmed();
    {
        QSignalBlocker block(m_ajaCardCombo);
        m_ajaCardCombo->clear();
        for (const Aja::Card& card : cards) {
            m_ajaCardCombo->addItem(card.name.isEmpty() ? card.spec : card.name, card.spec);
        }
        if (!chosen.isEmpty() && m_ajaCardCombo->findData(chosen) < 0) {
            const QString name = m_config.value(QStringLiteral("AJA_DEVICE_NAME")).trimmed();
            m_ajaCardCombo->addItem(QStringLiteral("%1 (not connected)").arg(name.isEmpty() ? chosen : name), chosen);
        }
        const int index = m_ajaCardCombo->findData(chosen);
        m_ajaCardCombo->setCurrentIndex(index >= 0 ? index : 0);
    }
    if (listed) {
        appendActivity(QStringLiteral("AJA cards: %1 found%2").arg(cards.size()).arg(sdk.isEmpty() ? QString() : QStringLiteral(" (NTV2 SDK %1)").arg(sdk)));
    }
    updateAjaChoices();
    updateDerivedState();
}

// the chosen AJA card's details; the inputs and audio sources it does not
// have stay listed, greyed out (a saved choice is never lost), and a chosen
// video input it does not have moves to its first one
void MainWindow::updateAjaChoices() {
    if (!m_ajaCardCombo) {
        return;
    }
    const QString spec = m_ajaCardCombo->currentData().toString();
    const Aja::Card* card = nullptr;
    for (const Aja::Card& entry : m_ajaCards) {
        if (entry.spec == spec) {
            card = &entry;
        }
    }
    for (int i = 0; i < m_ajaVideoInputCombo->count(); ++i) {
        setComboItemEnabled(m_ajaVideoInputCombo, i, !card || Aja::hasInput(*card, m_ajaVideoInputCombo->itemText(i)));
    }
    for (int i = 0; i < m_ajaAudioInputCombo->count(); ++i) {
        setComboItemEnabled(m_ajaAudioInputCombo, i, !card || Aja::hasAudio(*card, m_ajaAudioInputCombo->itemText(i)));
    }
    if (!card) {
        m_ajaDetailsLabel->setText(!spec.isEmpty()   ? QStringLiteral("Not connected now (the saved choice).")
                                   : !m_ajaListed    ? QString()
                                                     : QStringLiteral("No AJA card found. Is AJA's driver installed and the card in its slot? "
                                                                      "Then list the cards again."));
        return;
    }
    QStringList details;
    details << QStringLiteral("Model %1").arg(card->model.isEmpty() ? card->name : card->model);
    if (!card->serial.isEmpty()) {
        details << QStringLiteral("serial %1").arg(card->serial);
    }
    if (!card->driver.isEmpty()) {
        details << QStringLiteral("driver %1").arg(card->driver);
    }
    QString text = details.join(QStringLiteral(", ")) + QLatin1Char('.');
    text += QStringLiteral("\nInputs: %1. Audio: %2%3.")
                .arg(card->inputs.isEmpty() ? QStringLiteral("none") : Aja::describeInputs(card->inputs),
                     card->audio.isEmpty() ? QStringLiteral("none") : card->audio.join(QStringLiteral(", ")),
                     card->maxChannels > 0 ? QStringLiteral(", up to %1 channels").arg(card->maxChannels) : QString());
    if (!card->canCapture) {
        text += QStringLiteral("\nThis card cannot capture.");
    }
    m_ajaDetailsLabel->setText(text);
    if (!card->inputs.isEmpty() && !Aja::hasInput(*card, m_ajaVideoInputCombo->currentText())) {
        const QString previous = m_ajaVideoInputCombo->currentText();
        for (int i = 0; i < m_ajaVideoInputCombo->count(); ++i) {
            if (Aja::hasInput(*card, m_ajaVideoInputCombo->itemText(i))) {
                m_ajaVideoInputCombo->setCurrentIndex(i);
                break;
            }
        }
        appendActivity(QStringLiteral("AJA video input: %1 has no %2 - %3 instead").arg(card->name, previous, m_ajaVideoInputCombo->currentText()));
    }
}

// the modes the chosen video device lists
void MainWindow::refreshUvcModes() {
    const QString device = m_uvcVideoCombo ? m_uvcVideoCombo->currentData().toString() : QString();
    if (device != m_uvcModesDevice) {
        m_uvcModes = (device.isEmpty() || BackendController::testMode()) ? QList<Uvc::Mode>() : m_backend.listUvcModes(device);
        m_uvcModesDevice = device;
        if (m_uvcControls && !BackendController::testMode()) {
            m_uvcControls->setDevice(device);
        }
        if (!device.isEmpty()) {
            appendActivity(QStringLiteral("UVC %1: %2 modes listed").arg(m_uvcVideoCombo->currentText()).arg(m_uvcModes.size()));
        }
    }
    updateUvcModeChoices();
}

// format -> sizes -> rates, keeping each choice while the device offers it
// (and the saved one even before the device is listed)
void MainWindow::updateUvcModeChoices() {
    const auto refill = [](QComboBox* combo, QStringList items, const QString& keep) {
        // a saved choice stays only while the device's modes are unknown;
        // one the device does not offer falls back to Auto
        if (!keep.isEmpty() && !items.contains(keep) && items.size() <= 1) {
            items << keep;
        }
        QSignalBlocker block(combo);
        combo->clear();
        combo->addItems(items);
        combo->setCurrentIndex(qMax(0, combo->findText(keep)));
    };
    const auto current = [this](QComboBox* combo, const QString& key) {
        return combo->count() > 1 || combo->currentText() != Uvc::kAuto ? combo->currentText()
                                                                        : m_config.value(key, Uvc::kAuto);
    };
    const QString format = current(m_uvcFormatCombo, QStringLiteral("UVC_FORMAT_CHOICE"));
    refill(m_uvcFormatCombo, Uvc::formatChoices(m_uvcModes), format);
    // AVFoundation: a real size and rate once the device's modes are known
    const bool autoOk = Uvc::autoAllowed(Uvc::currentApi(), m_uvcModes, m_uvcModesDevice);
    const QString size = current(m_uvcSizeCombo, QStringLiteral("UVC_SIZE_CHOICE"));
    const QStringList sizes = Uvc::sizeChoices(m_uvcModes, m_uvcFormatCombo->currentText());
    refill(m_uvcSizeCombo, autoOk ? sizes : Uvc::withoutAuto(sizes), size);
    const QString rate = current(m_uvcRateCombo, QStringLiteral("UVC_FPS_CHOICE"));
    const QStringList rates = Uvc::rateChoices(m_uvcModes, m_uvcFormatCombo->currentText(), m_uvcSizeCombo->currentText(), m_uvcModesDevice);
    refill(m_uvcRateCombo, autoOk ? rates : Uvc::withoutAuto(rates), rate);
    updateUvcVbiNote();
    updateDerivedState();
}

// the VBI line choices: on the cards that carry VBI lines into the
// picture; a card that does not keeps them off
void MainWindow::updateDeckVbiState() {
    if (!m_deckVbiNote) {
        return;
    }
    const QString device = m_deckLinkCombo->currentData().toString();
    const DeckLinkDeviceInfo* info = nullptr;
    for (const DeckLinkDeviceInfo& candidate : std::as_const(m_devices)) {
        if (candidate.ffmpegName == device) {
            info = &candidate;
        }
    }
    const bool supported = info && info->supportsVbiLineMapping;
    for (QComboBox* combo : std::as_const(m_deckVbiLineCombos)) {
        combo->setEnabled(supported);
    }
    QString text;
    if (!info) {
        text = QStringLiteral("Choose a card. Cards that take the SDK's VANC source line mapping carry up to three VBI lines into the captured picture.");
    } else if (!supported) {
        text = QStringLiteral("%1 does not carry VBI lines into the picture (it does not take the SDK's VANC source line mapping).").arg(info->modelName);
    } else {
        QStringList lines;
        for (QComboBox* combo : std::as_const(m_deckVbiLineCombos)) {
            if (combo->currentText() != QStringLiteral("Off")) {
                lines << combo->currentText();
            }
        }
        text = lines.isEmpty() ? QStringLiteral("%1 takes the VANC source line mapping: up to three VBI lines into the picture.").arg(info->modelName)
                               : QStringLiteral("Line%1 %2 into the picture of the preview and the recordings.")
                                     .arg(lines.size() > 1 ? QStringLiteral("s") : QString(), lines.join(QStringLiteral(", ")));
    }
    m_deckVbiNote->setText(text);

    // the VBI frame: ffmpeg-ma's vbi_frame (vrecord patch 0104), NTSC and PAL
    // without the option the box can only be ticked off: a recording asked
    // for with it ticked stops (vrecord needs ffmpeg-ma's vbi_frame), so a
    // ticked box stays clickable
    const bool hasVbiFrame = m_backend.ffmpegHasDemuxerOption(QStringLiteral("decklink"), QStringLiteral("vbi_frame"));
    m_deckVbiFrameCheck->setEnabled(hasVbiFrame || m_deckVbiFrameCheck->isChecked());
    QString frameText;
    if (!hasVbiFrame) {
        frameText = QStringLiteral("This ffmpeg-ma has no vbi_frame option (vrecord's ffmpeg-ma patch 0104), so every VBI line cannot be recorded with it.");
        if (m_deckVbiFrameCheck->isChecked()) {
            frameText += QStringLiteral(" NTSC and PAL recordings from the card stop while the box is ticked: untick it to record them without the VBI lines.");
        }
    } else {
        frameText = QStringLiteral("Every VBI line: NTSC 720x512 (26 VBI rows above the 486-line picture), PAL 720x608 (32 rows above 576). "
                                   "HD is captured as before.");
        const QString report = m_backend.lastVbiFrameReport(device);
        if (!report.isEmpty()) {
            frameText += QStringLiteral(" Last preview: %1").arg(report.mid(report.indexOf(QLatin1Char(':')) + 2));
        }
    }
    m_deckVbiFrameNote->setText(frameText);
}

// what the device offers for VBI pin mode: its VBI sizes (720x608 PAL /
// 720x512 NTSC), and whether the chosen size is one
void MainWindow::updateUvcVbiNote() {
    if (!m_uvcVbiNote) {
        return;
    }
    QStringList vbiSizes;
    for (int i = 0; i < m_uvcSizeCombo->count(); ++i) {
        if (VideoModes::isVbiSize(m_uvcSizeCombo->itemText(i))) {
            vbiSizes << m_uvcSizeCombo->itemText(i);
        }
    }
    const QString size = m_uvcSizeCombo->currentText();
    QString text;
    if (VideoModes::isVbiSize(size)) {
        text = QStringLiteral("Recording the VBI lines: %1 is the picture with the 32 VBI rows above it.").arg(size);
    } else if (!vbiSizes.isEmpty()) {
        text = QStringLiteral("This device can deliver the VBI lines: choose %1 as the Size.").arg(vbiSizes.join(QStringLiteral(" or ")));
    } else if (m_uvcModes.isEmpty()) {
        text = QStringLiteral("A device that delivers the VBI lines lists 720x608 (PAL) or 720x512 (NTSC) as a size.");
    } else {
        text = QStringLiteral("This device lists no size with the VBI lines (720x608 PAL / 720x512 NTSC): it delivers the picture only.");
    }
    m_uvcVbiNote->setText(text);
}

void MainWindow::saveConfig() {
    syncConfigFromUi();
    QString errorMessage;
    if (!m_backend.saveConfig(m_config, &errorMessage)) {
        showError(errorMessage);
        return;
    }
    statusBar()->showMessage(QStringLiteral("Settings saved"), 3000);
}

// The shell captures with -format_code from the Standard choice: a deck sending
// a different mode is captured as blank frames ("No input signal"). The
// Standard therefore follows what the card has locked - here right before a
// session starts, and continuously while the live preview runs.
bool MainWindow::confirmInputStandard() {
    if (BackendController::testMode()) {
        return true;
    }
    if (m_config.value(QStringLiteral("DEVICE_INPUT_CHOICE")) == QStringLiteral("4")) {
        // the AJA card's input: as its preview last reported it, or read now
        const QString code = m_backend.detectAjaInput(m_config);
        if (VideoModes::forCode(code).isValid()) {
            followInputMode(code);
        }
        return true;
    }
    if (m_config.value(QStringLiteral("DEVICE_INPUT_CHOICE"), QStringLiteral("0")) != QStringLiteral("0")) {
        return true;
    }
    const QString device = m_config.value(QStringLiteral("DECKLINK_INPUT_CHOICE")).trimmed();
    if (!device.isEmpty()) {
        followInputMode(DeckLinkDiscovery::detectInputFormatCode(device, nullptr, true));
    }
    return true;
}

void MainWindow::followInputMode(const QString& formatCode) {
    if (formatCode.isEmpty() || m_backend.isShellRunning()) {
        return;
    }
    QString match;
    for (const QString& standard : VrecordOptions::standards()) {
        const QString code = standard == QStringLiteral("NTSC") ? QStringLiteral("ntsc")
                           : standard == QStringLiteral("PAL")  ? QStringLiteral("pal")
                                                                : standard.left(4);
        if (code == formatCode) {
            match = standard;
            break;
        }
    }
    if (match.isEmpty()) {
        return;
    }
    if (!standardIsAuto()) {
        // keep the chosen Standard; say once per input change that they differ
        if (match != inputStandard() && match != m_enforcedInputNotice) {
            m_enforcedInputNotice = match;
            appendActivity(QStringLiteral("Input is %1, but the Standard is set by hand to %2 (choose Auto to follow the input)")
                               .arg(match, inputStandard()));
            statusBar()->showMessage(QStringLiteral("Input is %1 - Standard set by hand to %2").arg(match, inputStandard()), 8000);
        }
        return;
    }
    m_enforcedInputNotice.clear();
    if (match == m_autoStandard) {
        return;
    }
    const QString previous = m_autoStandard;
    m_autoStandard = match;
    updateStandardState();
    updateDerivedState();
    appendActivity(QStringLiteral("Standard (Auto) now %1 to match the input (was %2)").arg(match, previous));
    statusBar()->showMessage(QStringLiteral("Standard follows the input: %1").arg(match), 6000);
}

bool MainWindow::standardIsAuto() const {
    return m_standardCombo->currentText().isEmpty() || m_standardCombo->currentText() == QStringLiteral("Auto");
}

QString MainWindow::inputStandard() const {
    return standardIsAuto() ? m_autoStandard : m_standardCombo->currentText();
}

void MainWindow::updateStandardState() {
    if (!m_standardStateLabel) {
        return;
    }
    const bool session = m_backend.isShellRunning();
    m_standardStateLabel->setText(!standardIsAuto() ? QStringLiteral("Set by hand - the input is not followed")
                                  : session         ? QStringLiteral("Auto - held at %1 for this session").arg(m_autoStandard)
                                                    : QStringLiteral("Auto - following the input: %1").arg(m_autoStandard));
}

namespace {
QString scanChoiceFor(const QString& order) {
    return order == QStringLiteral("tff") ? QStringLiteral("Interlaced (top field first)")
         : order == QStringLiteral("bff") ? QStringLiteral("Interlaced (bottom field first)")
         : order == QStringLiteral("prog") ? QStringLiteral("Progressive") : QString();
}
}  // namespace

void MainWindow::onUvcStandardChanged(int lines) {
    const QString name = lines == 525 ? QStringLiteral("NTSC (525 lines)") : QStringLiteral("PAL / SECAM (625 lines)");
    const QRadioButton* uvcRadio = m_inputChoiceRadios.value(QStringLiteral("3"));
    if (!uvcRadio || !uvcRadio->isChecked()) {
        return;
    }
    if (m_backend.isShellRunning()) {
        appendActivity(QStringLiteral("UVC input switched to %1 during the session: it keeps its standard - stop and start again to follow").arg(name));
        return;
    }
    if (!m_uvcFollowCheck->isChecked()) {
        appendActivity(QStringLiteral("UVC input is now %1 (not followed: \"Follow the input signal\" is off)").arg(name));
        return;
    }
#if defined(Q_OS_WIN) || defined(Q_OS_MACOS)
    // DirectShow with size and rate on Auto: the device lists the source's
    // standard first, so a preview that (re)starts opens in it by itself, and
    // the size stays Auto. The GV-USB2 filter also ends a running capture
    // when the source changes, and the preview restarts at once
    // (BackendController). Pinning the size here (as below) made the next
    // change reopen in the old standard: PAL -> NTSC took 8 s with two wrong
    // restarts (2026-12-09). The GV-USB2 direct (macOS) does the same:
    // gvusb2-capture on Auto takes the source's standard when it starts and
    // ends its capture when the source changes
#ifdef Q_OS_WIN
    const bool opensInSource = true;
#else
    const bool opensInSource = Uvc::isGvusb2Direct(m_uvcVideoCombo->currentData().toString());
#endif
    if (opensInSource && m_uvcSizeCombo->currentText() == Uvc::kAuto && m_uvcRateCombo->currentText() == Uvc::kAuto) {
        if (m_backend.isVideoPreviewActive() && !m_backend.isVideoPreviewStreaming()) {
            // a preview starting opens in what the source is now; if it
            // does not, the watch reports that again
            m_uvcControls->rearmStandardWatch();
            return;
        }
        const QString scan = scanChoiceFor(m_uvcControls->fieldOrder());
        if (!scan.isEmpty()) {
            setChoice(m_uvcScanCombo, scan, m_uvcScanCombo->currentText());
            updateDerivedState();
        }
        if (m_backend.isPreviewFollowingFormat()) {
            // the device switches the running capture itself and the
            // preview follows it (BackendController: sourceFormatChanged):
            // nothing here stops or restarts it. Should the device end the
            // stream instead, the preview restarts as below. The watch
            // reports the change, and again once the device switched: once
            if (lines == m_uvcFollowAnnounced) {
                return;
            }
            m_uvcFollowAnnounced = lines;
            appendActivity(QStringLiteral("UVC input is now %1 - the preview follows it without a restart%2")
                               .arg(name, scan.isEmpty() ? QString() : QStringLiteral(", %1").arg(scan)));
            statusBar()->showMessage(QStringLiteral("UVC input follows the signal: %1").arg(name), 6000);
            return;
        }
        appendActivity(QStringLiteral("UVC input is now %1 (size Auto: the device opens in it)%2").arg(name, scan.isEmpty() ? QString() : QStringLiteral(", %1").arg(scan)));
        statusBar()->showMessage(QStringLiteral("UVC input follows the signal: %1").arg(name), 6000);
        if (!m_backend.isVideoPreviewActive()) {
            QString error;
            m_uvcControls->switchStandard(lines, &error);   // for the next open; a device that follows needs none
            return;
        }
        // a running preview: a device that follows the source ends it itself
        // and it restarts; one that does not is restarted here, after it had
        // the time to (the GV-USB2 ends it 0.4-0.6 s after the change)
        const quint64 generation = m_backend.previewGeneration();
        QTimer::singleShot(1500, this, [this, generation, lines, name] {
            if (m_backend.previewGeneration() != generation || !m_backend.isVideoPreviewActive() || m_backend.isShellRunning()
                || m_uvcControls->currentLines() == lines) {
                return;   // restarted, stopped, or capturing that standard already
            }
            m_backend.stopVideoPreview();
            QString error;
            if (!m_uvcControls->switchStandard(lines, &error)) {
                appendActivity(QStringLiteral("UVC input is now %1, but the device did not switch: %2").arg(name, error));
            }
            startPreviewQuietly();
        });
        return;
    }
#endif
    // the driver changes standard only while nothing streams
    const bool restart = m_backend.isVideoPreviewActive();
    if (restart) {
        m_backend.stopVideoPreview();
    }
    QString error;
    if (!m_uvcControls->switchStandard(lines, &error)) {
        appendActivity(QStringLiteral("UVC input is now %1, but the device did not switch: %2").arg(name, error));
        if (restart) {
            startPreviewQuietly();
        }
        return;
    }
    // the device lists the new standard's modes: its raster and rate
    m_uvcModesDevice.clear();
    refreshUvcModes();
    const QString size = lines == 525 ? QStringLiteral("720x480") : QStringLiteral("720x576");
    const QString rate = lines == 525 ? QStringLiteral("29.97") : QStringLiteral("25");
    if (m_uvcSizeCombo->findText(size) >= 0) {
        m_uvcSizeCombo->setCurrentIndex(m_uvcSizeCombo->findText(size));
        updateUvcModeChoices();
    }
    if (m_uvcRateCombo->findText(rate) >= 0) {
        m_uvcRateCombo->setCurrentIndex(m_uvcRateCombo->findText(rate));
    }
    // the driver's field order until the picture shows its own (idet)
    const QString scan = scanChoiceFor(m_uvcControls->fieldOrder());
    if (!scan.isEmpty()) {
        setChoice(m_uvcScanCombo, scan, m_uvcScanCombo->currentText());
    }
    updateDerivedState();
    appendActivity(QStringLiteral("UVC input switched to %1: %2 at %3 fps, %4").arg(name, m_uvcSizeCombo->currentText(),
                                                                                  m_uvcRateCombo->currentText(), m_uvcScanCombo->currentText()));
    statusBar()->showMessage(QStringLiteral("UVC input follows the signal: %1").arg(name), 6000);
    if (restart) {
        startPreviewQuietly();
    }
}

// The device controls (input, standard, picture controls, signal) are one
// widget with one device watch: on the Video Preview tab it sits under the
// input preview while Input Mode is UVC - the picture and its controls
// together - and on the UVC tab where it always was. It moves to the tab
// that is shown.
void MainWindow::placeUvcControls() {
    if (!m_uvcControls || !m_uvcControlsPreviewSlot || !m_uvcControlsTabSlot || !m_tabs) {
        return;
    }
    const QRadioButton* uvcRadio = m_inputChoiceRadios.value(QStringLiteral("3"));
    const bool uvcMode = uvcRadio && uvcRadio->isChecked();
    QWidget* const shown = tabPage(m_tabs, m_tabs->currentIndex());
    const bool onPreview = m_previewTab && shown == m_previewTab;
    if (onPreview || shown == m_uvcTab) {
        QVBoxLayout* want = onPreview ? m_uvcControlsPreviewSlot : m_uvcControlsTabSlot;
        QVBoxLayout* other = onPreview ? m_uvcControlsTabSlot : m_uvcControlsPreviewSlot;
        if (want->indexOf(m_uvcControls) < 0) {
            other->removeWidget(m_uvcControls);
            want->insertWidget(0, m_uvcControls);   // reparents it to that tab, at the top
        }
    }
    m_uvcControls->setVisible(m_uvcControlsTabSlot->indexOf(m_uvcControls) >= 0 || uvcMode);
    // under the preview the Device Controls tab is there for Input Mode UVC;
    // the Scopes tab always
    if (m_underPreviewTabs) {
        m_underPreviewTabs->setTabVisible(0, uvcMode);
    }
}

void MainWindow::onUvcFieldOrder(const QString& order, const QString& detail) {
    const QString scan = scanChoiceFor(order);
    if (scan.isEmpty() || scan == m_uvcScanCombo->currentText()) {
        return;
    }
    if (m_backend.isShellRunning() || !m_uvcFollowCheck->isChecked()) {
        appendActivity(QStringLiteral("UVC picture looks %1 (%2), Scan stays %3").arg(scan, detail, m_uvcScanCombo->currentText()));
        return;
    }
    const QString previous = m_uvcScanCombo->currentText();
    setChoice(m_uvcScanCombo, scan, previous);
    updateDerivedState();
    appendActivity(QStringLiteral("UVC Scan set to %1 from the picture (%2; was %3)").arg(scan, detail, previous));
    statusBar()->showMessage(QStringLiteral("UVC field order follows the picture: %1").arg(scan), 6000);
}

// WSS on a PAL input (BackendController::readWss): follow it unless enforced
void MainWindow::onInputAspectDetected(const QString& aspect, const QString& detail) {
    if (m_backend.isShellRunning() || aspect == m_aspectRatioCombo->currentText()
        || VrecordOptions::isHdStandard(inputStandard())) {
        return;
    }
    if (m_enforceAspectCheck->isChecked()) {
        appendActivity(QStringLiteral("Input signals %1 (%2), but the aspect ratio is enforced as %3")
                           .arg(aspect, detail, m_aspectRatioCombo->currentText()));
        return;
    }
    const QString previous = m_aspectRatioCombo->currentText();
    setChoice(m_aspectRatioCombo, aspect, previous);
    appendActivity(QStringLiteral("Display aspect ratio set to %1 from the input (%2; was %3)").arg(aspect, detail, previous));
    statusBar()->showMessage(QStringLiteral("Aspect ratio follows the input: %1 (%2)").arg(aspect, detail), 6000);
    updateDerivedState();
    // the preview pane is shaped by the aspect: relaunch it
    if (m_backend.isVideoPreviewActive()) {
        m_backend.stopVideoPreview();
        startPreviewQuietly();
    }
}

// HD is 16:9: an HD input sets the display aspect to 16/9 (the shell flags an
// HD recording 4/3 otherwise) and remembers the SD aspect it replaced. An SD
// input gets the SD aspect back - after an HD input, and for the first SD
// input of a run (a 16/9 left by an HD input of an earlier run) - which is
// 4/3 unless one was picked by hand for SD (an SD signal says 16:9 only
// through PAL WSS, which sets it itself). Before, the 16/9 stayed: every SD
// input, test signal and playout after an HD input was shaped 16:9.
// Enforced: left alone.
void MainWindow::autoAspectForStandard() {
    if (!m_configLoaded) {
        return;   // the widgets hold defaults, not the saved input / aspect yet
    }
    bool known = true;
    QString input;
    const bool hd = activeInputHd(&known, &input);
    if (!known) {
        return;   // nothing to follow (UVC Auto size, audio only)
    }
    const bool first = !m_aspectEvaluated;
    m_aspectEvaluated = true;
    const bool wasHd = m_lastStandardHd;
    m_lastStandardHd = hd;
    if (m_enforceAspectCheck->isChecked()) {
        return;
    }
    const QString current = m_aspectRatioCombo->currentText();
    if (hd) {
        if (current != QStringLiteral("16/9")) {
            QSettings().setValue(QStringLiteral("decklink/sdAspect"), current);
            setChoice(m_aspectRatioCombo, QStringLiteral("16/9"), current);
            appendActivity(QStringLiteral("Display aspect ratio set to 16/9 for %1 (was %2)").arg(input, current));
        }
        return;
    }
    if (!wasHd && !first) {
        return;   // only on the change from HD: an SD choice made in this run stays
    }
    const QString sd = QSettings().value(QStringLiteral("decklink/sdAspect"), QStringLiteral("4/3")).toString();
    if (sd == current) {
        return;
    }
    setChoice(m_aspectRatioCombo, sd, current);
    appendActivity(QStringLiteral("Display aspect ratio %1 for %2 (was %3%4)").arg(sd, input, current, wasHd ? QStringLiteral(" for HD") : QString()));
    // the preview pane is shaped by the aspect (and a relaunch for the new
    // input mode would use the settings it started with): relaunch it
    QTimer::singleShot(0, this, [this] {
        if (m_backend.isVideoPreviewActive() && !m_backend.isShellRunning()) {
            m_backend.stopVideoPreview();
            startPreviewQuietly();
        }
    });
}

bool MainWindow::activeInputHd(bool* known, QString* label) const {
    *known = true;
    const QString input = currentRadioValue();
    if (input == QStringLiteral("3")) {
        // UVC: the shell flags an SD raster (720 / 704 x 480 / 486 / 576)
        // with the Aspect choice, so a DeckLink HD input must not leave it 16/9
        static const QRegularExpression size(QStringLiteral("^(\\d+)x(\\d+)$"));
        const QString chosen = m_uvcSizeCombo ? m_uvcSizeCombo->currentText() : QString();
        const auto match = size.match(chosen);
        if (label) {
            *label = QStringLiteral("UVC %1").arg(chosen);
        }
        if (!match.hasMatch()) {
            // Auto: the raster the device opened at, once the preview saw it
            const QSize opened = m_backend.uvcAutoRaster(m_uvcVideoCombo ? m_uvcVideoCombo->currentData().toString() : QString());
            if (opened.isValid()) {
                if (label) {
                    *label = QStringLiteral("UVC Auto (%1x%2)").arg(opened.width()).arg(opened.height());
                }
                return opened.height() > 576 && !VideoModes::sdRaster(opened.width(), opened.height()).isValid();
            }
            *known = false;
            return m_lastStandardHd;
        }
        // a VBI raster (720x608 / 720x512) is SD
        return match.captured(2).toInt() > 576 && !VideoModes::sdRaster(match.captured(1).toInt(), match.captured(2).toInt()).isValid();
    }
    if (input == QStringLiteral("1")) {
        if (label) {
            *label = QStringLiteral("DV");
        }
        return false;
    }
    if (input == QStringLiteral("2")) {
        *known = false;   // audio only: no picture
        return m_lastStandardHd;
    }
    if (label) {
        *label = inputStandard();
    }
    return VrecordOptions::isHdStandard(inputStandard());
}

QString MainWindow::sdAspect() const {
    // an SD input: the Aspect choice as it stands (also a WSS 16:9); an HD
    // input or one not known yet (UVC Auto size, audio only): the SD aspect
    // remembered for SD, not a 16/9 the Aspect box may still hold for HD
    bool known = true;
    if (!activeInputHd(&known) && known) {
        return m_aspectRatioCombo->currentText();
    }
    return QSettings().value(QStringLiteral("decklink/sdAspect"), QStringLiteral("4/3")).toString();
}

VrecordConfig MainWindow::outputConfig() const {
    VrecordConfig config = m_config;
    config.setValue(QStringLiteral("ASPECT_RATIO_CHOICE"), sdAspect());
    return config;
}

void MainWindow::applyCodecConstraints() {
    // only the codecs the container can carry (VrecordOptions: what ffmpeg muxes)
    const QString container = choiceValue(m_containerCombo);
    for (int i = 0; i < m_videoCodecCombo->count(); ++i) {
        setComboItemEnabled(m_videoCodecCombo, i, VrecordOptions::videoCodecFitsContainer(m_videoCodecCombo->itemText(i), container));
    }
    if (!VrecordOptions::videoCodecFitsContainer(m_videoCodecCombo->currentText(), container)) {
        const QString previous = m_videoCodecCombo->currentText();
        setChoice(m_videoCodecCombo, QStringLiteral("FFV1 version 3"), QStringLiteral("FFV1 version 3"));
        appendActivity(QStringLiteral("%1 video cannot be recorded to %2: video codec set to %3")
                           .arg(previous, m_containerCombo->currentText(), m_videoCodecCombo->currentText()));
    }
    for (int i = 0; i < m_audioCodecCombo->count(); ++i) {
        setComboItemEnabled(m_audioCodecCombo, i, VrecordOptions::audioCodecFitsContainer(m_audioCodecCombo->itemData(i).toString(), container));
    }
    if (!VrecordOptions::audioCodecFitsContainer(choiceValue(m_audioCodecCombo), container)) {
        const QString previous = m_audioCodecCombo->currentText();
        setChoice(m_audioCodecCombo, QStringLiteral("24-bit PCM"), QStringLiteral("24-bit PCM"));
        appendActivity(QStringLiteral("%1 audio cannot be recorded to %2: audio codec set to %3")
                           .arg(previous, m_containerCombo->currentText(), m_audioCodecCombo->currentText()));
    }
    m_audioBitDepthCombo->setEnabled(VrecordOptions::audioCodecHasBitDepth(choiceValue(m_audioCodecCombo)));
    m_ffv1SlicesCombo->setEnabled(m_videoCodecCombo->currentText() == QStringLiteral("FFV1 version 3"));
    m_audioModeBitDepthCombo->setEnabled(VrecordOptions::audioCodecHasBitDepth(choiceValue(m_audioModeCodecCombo)));
    // the DeckLink card's audio is 48 kHz: the script ignores the rate for it
    m_audioSampleRateCombo->setEnabled(!audioDeviceIsCard(m_audioDeviceCombo->currentData().toString()));

    // 2 capture channels: no mapping that reads channels 3 / 4
    const QString channels = m_captureChannelsCombo->currentText();
    const bool twoChannels = channels == QStringLiteral("2");
    for (int i = 0; i < m_audioMappingCombo->count(); ++i) {
        setComboItemEnabled(m_audioMappingCombo, i, !twoChannels || !VrecordOptions::mappingNeedsFourChannels(m_audioMappingCombo->itemText(i)));
    }
    if (twoChannels && VrecordOptions::mappingNeedsFourChannels(m_audioMappingCombo->currentText())) {
        setChoice(m_audioMappingCombo, QStringLiteral("1 Stereo Track (From Channels 1 & 2)"), QStringLiteral("1 Stereo Track (From Channels 1 & 2)"));
        appendActivity(QStringLiteral("2 capture channels: audio channel mapping set to %1").arg(m_audioMappingCombo->currentText()));
    }
    // monitored pair within the captured channels
    if (m_monitorPairCombo) {
        const int used = channels == QStringLiteral("4") ? 4 : qMax(2, channels.toInt());
        for (int i = 0; i < m_monitorPairCombo->count(); ++i) {
            setComboItemEnabled(m_monitorPairCombo, i, (i + 1) * 2 <= used);
        }
        if ((m_monitorPairCombo->currentIndex() + 1) * 2 > used) {
            m_monitorPairCombo->setCurrentIndex(0);
            m_previewMeter->setMonitorPair(0);
        }
    }
}

void MainWindow::startRecord() {
    if (!BackendController::testMode() && m_backend.isShellRunning()) {
        // the button doubles as Stop while a session runs
        if (m_backend.shellMode() == QStringLiteral("record") && m_recordStopReason.isEmpty()) {
            m_recordStopReason = QStringLiteral("manual");
        }
        m_backend.stopShell();
        return;
    }
    syncConfigFromUi();
    if (!confirmInputStandard()) {
        return;
    }
    QString errorMessage;
    // the backend releases the card (preview, playout, test signal) and runs
    // `vrecord -r`: ffmpeg encodes and ffplay opens as the monitor, exactly
    // as the GTK frontend does
    if (!m_backend.startRecord(m_config, &errorMessage)) {
        showError(errorMessage);
        startPreviewQuietly();
        return;
    }
    if (m_testSignalOutputCheck->isChecked()) {
        m_testSignalOutputCheck->setChecked(false);
    }
    statusBar()->showMessage(QStringLiteral("Recording %1 - close the player window to stop").arg(m_config.outputFilename()), 8000);
}

void MainWindow::startPassthrough() {
    if (!BackendController::testMode() && m_backend.isShellRunning()) {
        m_backend.stopShell();
        return;
    }
    syncConfigFromUi();
    if (!confirmInputStandard()) {
        return;
    }
    QString errorMessage;
    if (!m_backend.startPassthrough(m_config, &errorMessage)) {
        showError(errorMessage);
        startPreviewQuietly();
    }
}

void MainWindow::startAudioCheck() {
    if (!BackendController::testMode() && m_backend.isShellRunning()) {
        m_backend.stopShell();
        return;
    }
    syncConfigFromUi();
    QString errorMessage;
    if (!m_backend.startAudioCheck(m_config, &errorMessage)) {
        showError(errorMessage);
        startPreviewQuietly();
    }
}
void MainWindow::startFileOutput() {
    syncConfigFromUi();
    QString errorMessage;
    if (!m_backend.startFileOutput(outputConfig(), &errorMessage)) {
        showError(errorMessage);
        return;
    }
    updatePreviewButton();
    statusBar()->showMessage(QStringLiteral("Playing %1 to the hardware output (%2)")
                                 .arg(m_playFileEdit->text().trimmed(), m_backend.fileOutputDescription()), 5000);
}

void MainWindow::stopAllOutputs() {
    syncConfigFromUi();
    QString errorMessage;
    if (!m_backend.stopAllOutputs(m_config, &errorMessage)) {
        showError(errorMessage);
        return;
    }
    if (m_testSignalOutputCheck->isChecked()) {
        m_testSignalOutputCheck->setChecked(false);
    }
    m_outputView->clearFrame(QStringLiteral("No hardware output running"));
    statusBar()->showMessage(QStringLiteral("Stopped all hardware output"), 3000);
}

void MainWindow::setTestSignalOutput() {
    syncConfigFromUi();
    QString errorMessage;
    const bool enabled = m_testSignalOutputCheck->isChecked();
    if (!m_backend.setTestSignalOutput(outputConfig(), enabled, &errorMessage)) {
        m_testSignalOutputCheck->blockSignals(true);
        m_testSignalOutputCheck->setChecked(!enabled);
        m_testSignalOutputCheck->blockSignals(false);
        syncConfigFromUi();
        showError(errorMessage);
        return;
    }
    if (!enabled) {
        m_outputView->clearFrame(QStringLiteral("No hardware output running"));
    }
    updatePreviewButton();
    statusBar()->showMessage(enabled
                                 ? QStringLiteral("Starting test signal output...")
                                 : QStringLiteral("Stopped test signal output"),
                             3000);
}

void MainWindow::togglePreview() {
    if (m_backend.isVideoPreviewActive()) {
        m_backend.stopVideoPreview();
        m_inputView->clearFrame(QStringLiteral("Live preview stopped"));
        updatePreviewButton();
        statusBar()->showMessage(QStringLiteral("Live preview stopped"), 3000);
        return;
    }
    syncConfigFromUi();
    QString errorMessage;
    if (!m_backend.startVideoPreview(m_config, &errorMessage)) {
        showError(errorMessage);
        return;
    }
    // only a half-duplex card gives its output up for the preview (the
    // backend stopped the generator / playout then). A full-duplex card
    // (Intensity Pro 4K) and a UVC device leave the test signal running: its
    // tick and the output pane stay
    if (m_testSignalOutputCheck->isChecked() && !m_backend.isManagedTestSignalActive()) {
        m_testSignalOutputCheck->blockSignals(true);
        m_testSignalOutputCheck->setChecked(false);
        m_testSignalOutputCheck->blockSignals(false);
    }
    if (!m_backend.isManagedTestSignalActive() && !m_backend.isFileOutputActive()) {
        m_outputView->clearFrame(QStringLiteral("No hardware output running"));
    }
    updatePreviewButton();
    statusBar()->showMessage(QStringLiteral("Live input preview starting"), 3000);
}

void MainWindow::togglePlayPause() {
    if (!m_backend.isFileOutputActive()) {
        startFileOutput();
        return;
    }
    if (!m_backend.togglePauseFileOutput()) {
        showError(QStringLiteral("Could not toggle the playout pause state."));
        return;
    }
    updateTransportUi();
}

void MainWindow::stepPlayback(int frames) {
    QString errorMessage;
    if (!m_backend.stepFileOutput(frames, &errorMessage)) {
        showError(errorMessage);
        return;
    }
    updateTransportUi();
}

// playing keeps playing from there; paused stays paused on that frame (card
// and pane); cued / halted moves the cue
void MainWindow::jumpToFrame(qint64 frame) {
    const double fps = m_backend.fileOutputFps() > 0 ? m_backend.fileOutputFps() : 25.0;
    QString errorMessage;
    if (!m_backend.seekFileOutput(double(qMax<qint64>(frame, 0)) / fps, &errorMessage)) {
        showError(errorMessage);
        return;
    }
    updateTransportUi();
}

void MainWindow::seekToSlider() {
    m_sliderDragging = false;
    const double duration = m_backend.fileOutputDurationSeconds();
    if (duration <= 0) {
        return;
    }
    QString errorMessage;
    if (!m_backend.seekFileOutput(qMin(double(m_seekSlider->value()), duration), &errorMessage)) {
        showError(errorMessage);
        return;
    }
    updateTransportUi();
}

void MainWindow::refreshFeeds() {
    // frames are pushed by the feeds; this tick only drives the transport
    // readout and the button states
    updateTransportUi();
    if (!m_backend.isVideoPreviewActive() && m_previewToggleButton->text() == QStringLiteral("Stop Preview")) {
        updatePreviewButton();
    }
}

// HH:MM:SS:FF at the nominal (rounded) frame rate, non-drop-frame
QString MainWindow::formatTimecode(qint64 frames, qint64 nominal) {
    if (nominal <= 0) {
        nominal = 25;
    }
    frames = qMax<qint64>(frames, 0);
    const qint64 seconds = frames / nominal;
    return QStringLiteral("%1:%2:%3:%4").arg(seconds / 3600, 2, 10, QLatin1Char('0'))
        .arg((seconds / 60) % 60, 2, 10, QLatin1Char('0'))
        .arg(seconds % 60, 2, 10, QLatin1Char('0'))
        .arg(frames % nominal, 2, 10, QLatin1Char('0'));
}

qint64 MainWindow::fileOutputNominalFps() const {
    const double fps = m_backend.fileOutputFps() > 0 ? m_backend.fileOutputFps() : 25.0;
    return qMax<qint64>(1, qRound64(fps));
}

// the frame the timecode field shows, clamped to the file; -1 while a part
// is still blank (mid-typing)
qint64 MainWindow::timecodeEditFrame() const {
    const QStringList parts = m_timecodeEdit->text().split(QLatin1Char(':'));
    if (parts.size() != 4) {
        return -1;
    }
    qint64 values[4];
    for (int i = 0; i < 4; ++i) {
        bool ok = false;
        values[i] = parts.at(i).trimmed().toLongLong(&ok);
        if (!ok || parts.at(i).trimmed().isEmpty()) {
            return -1;
        }
    }
    const qint64 nominal = fileOutputNominalFps();
    qint64 frame = ((values[0] * 60 + values[1]) * 60 + values[2]) * nominal + qMin<qint64>(values[3], nominal - 1);
    const qint64 last = qRound64(m_backend.fileOutputDurationSeconds() * m_backend.fileOutputFps()) - 1;
    if (last >= 0) {
        frame = qMin(frame, last);
    }
    return qMax<qint64>(frame, 0);
}

void MainWindow::seekToTimecodeEdit() {
    const qint64 frame = timecodeEditFrame();
    if (frame < 0 || m_backend.fileOutputDurationSeconds() <= 0) {
        return;
    }
    jumpToFrame(frame);
}

// wheel / Up / Down on a part of the timecode: step that part, show it at
// once, and seek after the debounce (a fast scroll seeks once at the end)
void MainWindow::stepTimecodeEdit(int steps) {
    if (!m_timecodeEdit->isEnabled() || steps == 0) {
        return;
    }
    qint64 frame = timecodeEditFrame();
    if (frame < 0) {
        frame = qRound64(m_backend.fileOutputPositionSeconds() * m_backend.fileOutputFps());
    }
    const qint64 nominal = fileOutputNominalFps();
    // cursor position -> part: HH 0-2, MM 3-5, SS 6-8, FF 9-
    const int cursor = m_timecodeEdit->cursorPosition();
    const int part = qBound(0, cursor / 3, 3);
    const qint64 unit = part == 0 ? 3600 * nominal : part == 1 ? 60 * nominal : part == 2 ? nominal : 1;
    frame += steps * unit;
    const qint64 last = qRound64(m_backend.fileOutputDurationSeconds() * m_backend.fileOutputFps()) - 1;
    frame = qBound<qint64>(0, frame, qMax<qint64>(0, last));
    m_timecodeEdit->setText(formatTimecode(frame, nominal));
    m_timecodeEdit->setCursorPosition(cursor);
    m_timecodeSeekTimer->start();
}

void MainWindow::updateTransportUi() {
    const bool active = m_backend.isFileOutputActive();
    const bool paused = m_backend.isFileOutputPaused();
    m_playPauseButton->setIcon(builtinIcon(active && !paused ? QStyle::SP_MediaPause : QStyle::SP_MediaPlay));
    const double duration = m_backend.fileOutputDurationSeconds();
    const double position = m_backend.fileOutputPositionSeconds();
    const double fps = m_backend.fileOutputFps() > 0 ? m_backend.fileOutputFps() : 25.0;
    const qint64 nominal = fileOutputNominalFps();
    // don't overwrite the field while it is being edited
    if (!m_timecodeEdit->hasFocus()) {
        m_timecodeEdit->setText(formatTimecode(qRound64(position * fps), nominal));
    }
    m_positionLabel->setText(QStringLiteral("/ %1").arg(formatTimecode(qRound64(duration * fps), nominal)));
    m_timecodeEdit->setEnabled(duration > 0);
    // the transport state lives on the play / pause button
    QString playTip = QStringLiteral("Play / Pause (holds the exact frame)");
    if (active && paused) {
        playTip = QStringLiteral("Paused - press to continue from this frame");
    } else if (!active && m_backend.isFileOutputCued()) {
        playTip = m_backend.isPreviewRelaying() ? QStringLiteral("Halted (live relay on the output) - press to continue from this frame")
                                                : QStringLiteral("Cued - press to play from this frame");
    }
    m_playPauseButton->setToolTip(playTip);
    m_seekSlider->setEnabled(duration > 0);
    if (!m_sliderDragging && duration > 0) {
        m_seekSlider->blockSignals(true);
        m_seekSlider->setMaximum(int(std::ceil(duration)));
        m_seekSlider->setValue(int(position));
        m_seekSlider->blockSignals(false);
    }
}

void MainWindow::applyVideoOutputConnection() {
    syncConfigFromUi();
    QString errorMessage;
    QString note;
    // the mode the outputs go out in (the test signal's: Output Standard, or
    // on Auto the pattern's / capture standard): Auto switches the connectors
    // that can carry it on
    const VrecordConfig config = outputConfig();
    const VideoMode mode = m_backend.outputModeForTestSignal(config);
    if (!m_backend.applyVideoOutputConnection(config, &errorMessage, &mode, &note)) {
        showError(errorMessage);
        return;
    }
    const QString text = QStringLiteral("Video output connector: %1%2")
                             .arg(m_videoOutputConnectionCombo->currentText(), note.isEmpty() ? QStringLiteral(" (SDK verified)")
                                                                                              : QStringLiteral(" - %1").arg(note));
    appendActivity(text);
    statusBar()->showMessage(text, 6000);
}

// --screenshots <folder>: one PNG per main tab, for release notes and docs.
// The window is shown with a throwaway config (default settings), so no
// saved paths, names or IDs of whoever runs it end up in the images; run
// with QT_QPA_PLATFORM=offscreen and nothing appears on screen.
QStringList MainWindow::saveScreenshots(const QString& folder) {
    QDir().mkpath(folder);
    const QString scratch = QDir(folder).filePath(QStringLiteral("screenshot-settings.conf"));
    const auto removeScratch = [&scratch] {
        for (const QString& suffix : {QString(), QStringLiteral(".bak"), QStringLiteral(".tmp")}) {
            QFile::remove(scratch + suffix);
        }
    };
    removeScratch();
    m_config = VrecordConfig::load(QStringLiteral("vrecord"), scratch);
    populateFromConfig();
    // the scopes show 75% colour bars (no capture runs here); the user's
    // scope settings (QSettings scopes/...) are put back afterwards
    QHash<QString, QVariant> userScopeSettings;
    {
        QSettings settings;
        settings.beginGroup(QStringLiteral("scopes"));
        for (const QString& key : settings.allKeys()) {
            userScopeSettings.insert(key, settings.value(key));
        }
    }
    // the scopes as a fresh install has them: on, the Scopes tab under the
    // input preview, the default waveform monitor there, the group window's
    // defaults (waveform monitor, vectorscope, RGB parade, Video)
    QSettings().remove(QStringLiteral("scopes"));
    m_scopeDock->setScopesEnabled(true);
    m_scopeDock->miniHost()->scopeSlot()->applySettings(Scopes::Settings());
    m_underPreviewTabs->setCurrentIndex(1);
    // a test signal running, as on a capture machine with the card's output
    // looped back to its input: one frame of the configured pattern (the
    // defaults: SMPTE SD bars 75%, NTSC) drawn by ffmpeg as the card gets it,
    // sent again at the signal's frame rate to both panes, the meters and the
    // scopes. Without ffmpeg: the scopes' own 75% bars and empty panes.
    // (the pattern, standard and aspect as the controls show them: a fresh
    // config holds only what was saved)
    syncConfigFromUi();
    BackendController::TestSignalStill still;
    QString stillError;
    const bool haveStill = m_backend.renderTestSignalStill(m_config, &still, &stillError);
    // paced by the clock, not the timer's interval (Windows timers are too
    // coarse for 29.97): a frame on the first tick after each frame time, and
    // after a stall (a grab) on from now, without a burst of catch-up frames
    QElapsedTimer signalClock;
    qint64 signalFrames = 0;
    QTimer signalFeed;
    if (haveStill) {
        const double fps = still.mode.fps() > 0 ? still.mode.fps() : 25.0;
        connect(&signalFeed, &QTimer::timeout, this, [this, &still, &signalClock, &signalFrames, fps] {
            const qint64 due = qint64(double(signalClock.nsecsElapsed()) * fps / 1e9);
            if (due <= signalFrames) {
                return;
            }
            signalFrames = due;
            m_inputView->setFrame(still.picture);
            m_outputView->setFrame(still.picture);
            m_previewMeter->setLevels(still.peakDb, still.rmsDb);
            m_outputMeter->setLevels(still.peakDb, still.rmsDb);
            // the scopes' feed takes every 2nd frame (scopeFeedArguments)
            if ((signalFrames & 1) == 0) {
                m_scopeHub->inject(still.scope);
            }
        });
        signalFeed.setTimerType(Qt::PreciseTimer);
        signalClock.start();
        signalFeed.start(2);
    } else {
        fprintf(stderr, "screenshots: no test signal picture (%s); the scopes show their own bars\n", qPrintable(stillError));
        m_scopeHub->inject(Scopes::colourBars(720, 576, 625));
    }
    // what the window shows while that signal runs: the panes' lines, the
    // ticked Test signal output, Stop Preview (signals blocked: nothing starts)
    const auto showSignalRunning = [this, haveStill, &still](bool uvcInput) {
        if (!haveStill) {
            return;
        }
        m_inputView->setCaption(uvcInput ? QString() : still.inputCaption);
        m_outputView->setCaption(still.outputCaption);
        {
            const QSignalBlocker block(m_testSignalOutputCheck);
            m_testSignalOutputCheck->setChecked(true);
        }
        updateDerivedState();   // the notes and summaries say so too
        m_previewToggleButton->setText(QStringLiteral("Stop Preview"));
        m_previewToggleButton->setIcon(builtinIcon(QStyle::SP_MediaStop));
    };
    // neutral sample values, so the derived fields (output filename,
    // warnings) look like a real session
    // a folder that exists on every install and belongs to no user
#ifdef Q_OS_WIN
    const QString sampleDir = QStringLiteral("C:/Users/Public/Videos");
#else
    const QString sampleDir = QDir::tempPath();
#endif
    m_dirEdit->setText(QDir::toNativeSeparators(QDir(sampleDir).exists() ? sampleDir : QDir::tempPath()));
    m_idEdit->setText(QStringLiteral("Tape_0001"));
    m_technicianEdit->setText(QStringLiteral("Operator"));
    updateDerivedState();
    // tall enough for the Video Preview page with 4:3 pictures in both panes
    resize(1380, 1030);
    show();
    const auto settle = [] {
        for (int i = 0; i < 10; ++i) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
        }
    };
    // then as wide and tall as that page needs: no scroll bars, nothing cut
    // off at the edges (the fonts differ between systems)
    for (int i = 0; i < m_tabs->count(); ++i) {
        auto* scroll = qobject_cast<QScrollArea*>(m_tabs->widget(i));
        if (!scroll || tabPage(m_tabs, i) != m_previewTab) {
            continue;
        }
        m_tabs->setCurrentIndex(i);
        settle();
        for (int pass = 0; pass < 4 && scroll->horizontalScrollBar()->maximum() > 0; ++pass) {
            resize(width() + scroll->horizontalScrollBar()->maximum() + 2, height());
            settle();
        }
        for (int pass = 0; pass < 4 && scroll->verticalScrollBar()->maximum() > 0; ++pass) {
            resize(width(), height() + scroll->verticalScrollBar()->maximum() + 2);
            settle();
        }
    }
    // events for MS of real time (timers fire on time: the running signal's
    // frames keep coming)
    const auto runFor = [](int ms) {
        QEventLoop loop;
        QTimer::singleShot(ms, &loop, &QEventLoop::quit);
        loop.exec();
    };
    // before a grab: the panes' fps and the scopes' frames/s are measured
    // over the last second, so a little more than that of the signal
    const auto signalSecond = [&runFor, haveStill] {
        if (haveStill) {
            runFor(1200);
        }
    };
    settle();
    // the Installed components / FFmpeg Status boxes fill from a worker
    // thread (normally started by a timer): start it now and wait for it
    // (up to 60 s) so they are not shot mid-check
    refreshComponents();
    QElapsedTimer waited;
    waited.start();
    while (m_componentsChecking && waited.elapsed() < 60000) {
        runFor(50);
    }
    settle();
    // the home folder (user name) never appears in an image: every path
    // under it shows as ~
    const QString home = QDir::homePath();
    const auto scrub = [&home, &scratch](QString text) {
        // the throwaway config shows as the real one's usual location
        text.replace(QDir::toNativeSeparators(scratch), QDir::toNativeSeparators(QStringLiteral("~/.vrecord.conf")), Qt::CaseInsensitive);
        text.replace(scratch, QStringLiteral("~/.vrecord.conf"), Qt::CaseInsensitive);
        for (const QString& form : {home, QDir::toNativeSeparators(home)}) {
            text.replace(form, QStringLiteral("~"), Qt::CaseInsensitive);
        }
        return text;
    };
    const auto scrubAll = [this, &scrub] {
        for (QLabel* label : findChildren<QLabel*>()) {
            const QString clean = scrub(label->text());
            if (clean != label->text()) {
                label->setText(clean);
            }
        }
        for (QLineEdit* edit : findChildren<QLineEdit*>()) {
            const QString clean = scrub(edit->text());
            if (clean != edit->text()) {
                const QSignalBlocker block(edit);
                edit->setText(clean);
            }
        }
        for (QPlainTextEdit* edit : findChildren<QPlainTextEdit*>()) {
            const QString clean = scrub(edit->toPlainText());
            if (clean != edit->toPlainText()) {
                edit->setPlainText(clean);
            }
        }
    };
    QStringList saved;
    for (int i = 0; i < m_tabs->count(); ++i) {
        m_tabs->setCurrentIndex(i);
        settle();
        showSignalRunning(false);
        signalSecond();
        showSignalRunning(false);   // (the window's own refreshes ran meanwhile)
        scrubAll();
        settle();
        QString slug = m_tabs->tabText(i).toLower();
        slug.replace(QRegularExpression(QStringLiteral("[^a-z0-9]+")), QStringLiteral("-"));
        const QString path = QDir(folder).filePath(QStringLiteral("vrecord-qt6-%1-%2.png").arg(i + 1, 2, 10, QLatin1Char('0')).arg(slug));
        if (grab().save(path)) {
            saved << path;
        }
    }
    // the Video Preview tab once more with Input Mode UVC: the device
    // controls under the input preview (placeUvcControls). The radio is set
    // with its signals blocked: no device listing, no preview
    if (QRadioButton* uvcRadio = m_inputChoiceRadios.value(QStringLiteral("3")); uvcRadio && m_previewTab) {
        QRadioButton* was = nullptr;
        for (QRadioButton* radio : std::as_const(m_inputChoiceRadios)) {
            if (radio->isChecked()) {
                was = radio;
            }
        }
        {
            const QSignalBlocker block(uvcRadio);
            uvcRadio->setChecked(true);
        }
        for (int i = 0; i < m_tabs->count(); ++i) {
            if (tabPage(m_tabs, i) == m_previewTab) {
                m_tabs->setCurrentIndex(i);
            }
        }
        placeUvcControls();
        settle();
        showSignalRunning(true);
        signalSecond();
        showSignalRunning(true);
        scrubAll();
        settle();
        const QString path = QDir(folder).filePath(QStringLiteral("vrecord-qt6-01-video-preview-uvc.png"));
        if (grab().save(path)) {
            saved << path;
        }
        if (was && was != uvcRadio) {
            const QSignalBlocker block(was);
            was->setChecked(true);
        }
        placeUvcControls();
    }
    // the scopes' group window, Quad
    m_scopeDock->openGroupWindow();
    if (ScopeGroupWindow* group = m_scopeDock->groupWindow()) {
        group->setLayoutMode(2);
        group->resize(1280, 760);
        settle();
        m_scopeHub->refresh();   // the new views draw the current frame (also without the feed)
        signalSecond();
        settle();
        settle();
        const QString path = QDir(folder).filePath(QStringLiteral("vrecord-qt6-08-scopes.png"));
        if (group->grab().save(path)) {
            saved << path;
        }
        group->close();
        settle();
    }
    // the README's two pictures (copied to Resources/Documentation/images):
    // the Video Preview page as a capture machine shows it with a source
    // playing into a DeckLink card, with the standards mixed across the
    // documentation:
    //   vrecord-qt6-device-preview.png  PAL, EBU bars into the card, nothing
    //                                   on its output
    //   vrecord-qt6-relay.png           NTSC, SMPTE bars into the card, and
    //                                   "Relay live feed to the device output"
    //                                   on: the card's output carries the input
    // each as the window shows that state (captions, meters, the output
    // controls the relay turns off); signals blocked: nothing starts
    signalFeed.stop();
    if (QRadioButton* deckRadio = m_inputChoiceRadios.value(QStringLiteral("0")); deckRadio && m_previewTab) {
        QRadioButton* was = nullptr;
        for (QRadioButton* radio : std::as_const(m_inputChoiceRadios)) {
            if (radio->isChecked()) {
                was = radio;
            }
        }
        {
            const QSignalBlocker block(deckRadio);
            deckRadio->setChecked(true);
        }
        placeUvcControls();
        for (int i = 0; i < m_tabs->count(); ++i) {
            if (tabPage(m_tabs, i) == m_previewTab) {
                m_tabs->setCurrentIndex(i);
            }
        }
        m_underPreviewTabs->setCurrentIndex(1);
        const bool relayWas = m_previewRelayCheck->isChecked();
        const bool testSignalWas = m_testSignalOutputCheck->isChecked();
        const QString patternWas = m_testPatternCombo->currentText();
        const auto readmeShot = [&](const QString& file, const QString& standard, const QString& pattern, bool relay) {
            VrecordConfig shotConfig = m_config;
            shotConfig.setValue(QStringLiteral("STANDARD_CHOICE"), standard);
            shotConfig.setValue(QStringLiteral("TEST_SIGNAL_PATTERN_CHOICE"), pattern);
            BackendController::TestSignalStill shot;
            QString error;
            if (!m_backend.renderTestSignalStill(shotConfig, &shot, &error)) {
                fprintf(stderr, "screenshots: %s left out, no %s picture (%s)\n", qPrintable(file), qPrintable(pattern), qPrintable(error));
                return;
            }
            {
                const QSignalBlocker blockRelay(m_previewRelayCheck);
                const QSignalBlocker blockSignal(m_testSignalOutputCheck);
                const QSignalBlocker blockPattern(m_testPatternCombo);
                m_previewRelayCheck->setChecked(relay);
                m_testSignalOutputCheck->setChecked(false);
                setComboValue(m_testPatternCombo, pattern);
            }
            updateDerivedState();
            // the card's input at its frame rate: the input pane, its meter
            // and the scopes; with the relay the output pane and its meter
            // too (the monitored pair, 1/2)
            const double fps = shot.mode.fps() > 0 ? shot.mode.fps() : 25.0;
            QElapsedTimer clock;
            qint64 frames = 0;
            QTimer feed;
            connect(&feed, &QTimer::timeout, this, [&] {
                const qint64 due = qint64(double(clock.nsecsElapsed()) * fps / 1e9);
                if (due <= frames) {
                    return;
                }
                frames = due;
                m_inputView->setFrame(shot.picture);
                m_previewMeter->setLevels(shot.peakDb, shot.rmsDb);
                if ((frames & 1) == 0) {
                    m_scopeHub->inject(shot.scope);   // every 2nd frame, as the feed
                }
                if (relay) {
                    m_outputView->setFrame(shot.picture);
                    m_outputMeter->setLevels({shot.peakDb.value(0, -120.0f), shot.peakDb.value(1, -120.0f)},
                                             {shot.rmsDb.value(0, -120.0f), shot.rmsDb.value(1, -120.0f)});
                }
            });
            feed.setTimerType(Qt::PreciseTimer);
            clock.start();
            feed.start(2);
            const auto showState = [&] {
                m_inputView->setCaption(shot.inputCaption);
                if (relay) {
                    m_outputView->setCaption(QStringLiteral("relay: live input on the output"));
                } else {
                    m_outputView->setCaption(QString());
                    m_outputView->clearFrame(QStringLiteral("No hardware output running"));
                    m_outputMeter->setLevels({}, {});
                }
                m_previewToggleButton->setText(QStringLiteral("Stop Preview"));
                m_previewToggleButton->setIcon(builtinIcon(QStyle::SP_MediaStop));
            };
            showState();
            settle();
            // two seconds: the scopes' frames/s then counts only this signal
            runFor(2200);
            showState();   // (the window's own refreshes ran meanwhile)
            scrubAll();
            settle();
            const QString path = QDir(folder).filePath(file);
            if (grab().save(path)) {
                saved << path;
            }
            feed.stop();
        };
        readmeShot(QStringLiteral("vrecord-qt6-device-preview.png"), QStringLiteral("PAL"), QStringLiteral("EBU Bars (75%)"), false);
        readmeShot(QStringLiteral("vrecord-qt6-relay.png"), QStringLiteral("NTSC"), QStringLiteral("SMPTE SD Bars (75%)"), true);
        {
            const QSignalBlocker blockRelay(m_previewRelayCheck);
            const QSignalBlocker blockSignal(m_testSignalOutputCheck);
            const QSignalBlocker blockPattern(m_testPatternCombo);
            m_previewRelayCheck->setChecked(relayWas);
            m_testSignalOutputCheck->setChecked(testSignalWas);
            setComboValue(m_testPatternCombo, patternWas);
        }
        if (was && was != deckRadio) {
            const QSignalBlocker block(was);
            was->setChecked(true);
        }
        placeUvcControls();
        updateDerivedState();
    }
    {
        QSettings settings;
        settings.remove(QStringLiteral("scopes"));
        for (auto it = userScopeSettings.cbegin(); it != userScopeSettings.cend(); ++it) {
            settings.setValue(QStringLiteral("scopes/") + it.key(), it.value());
        }
    }
    if (haveStill) {
        const QSignalBlocker block(m_testSignalOutputCheck);
        m_testSignalOutputCheck->setChecked(false);
    }
    m_inputView->setCaption(QString());
    m_inputView->clearFrame();
    m_outputView->setCaption(QString());
    m_outputView->clearFrame(QStringLiteral("No hardware output running"));
    updatePreviewButton();
    m_autosaveTimer->stop();
    removeScratch();
    return saved;
}

QStringList MainWindow::runSelfTest() {
    QStringList results;
    // CI runners have no DeckLink card or driver: with
    // VRECORD_SELFTEST_ALLOW_NO_HARDWARE=1 and no device found, the checks
    // that need a card report SKIP instead of FAIL (without the variable a
    // missing card still fails, as it should on a capture machine)
    bool noHardware = false;
    static const QStringList hardwareChecks{
        QStringLiteral("Refresh Devices populates the card list"),
        // Record refuses without a card ("Select a DeckLink device first.")
        QStringLiteral("Record action runs the backend with -r"),
        QStringLiteral("Play File to Output streams the file to the decklink output"),
        QStringLiteral("Player step control seeks the playout"),
        QStringLiteral("Output connector list matches the device hardware"),
        QStringLiteral("Pause toggle holds the playout"),
        QStringLiteral("Resume returns the playout to playing"),
        QStringLiteral("Stop Output stops tracked outputs"),
        QStringLiteral("Test signal checkbox starts the generator on the selected device"),
        QStringLiteral("Test signal checkbox stop kills the tracked process"),
        QStringLiteral("Video Output connector applies through the SDK")};
    const auto check = [&](const QString& name, bool ok, const QString& detail = QString()) {
        if (!ok && noHardware && hardwareChecks.contains(name)) {
            results << QStringLiteral("SKIP: %1 (no DeckLink device - CI mode)").arg(name);
            selfTestTrace(results.last());
            return;
        }
        results << QStringLiteral("%1: %2%3").arg(ok ? QStringLiteral("PASS") : QStringLiteral("FAIL"),
                                                 name,
                                                 detail.isEmpty() ? QString() : QStringLiteral(" - %1").arg(detail));
        selfTestTrace(results.last());   // progress: a hang shows where
    };

    // run the whole self-test on a THROWAWAY config in the package root:
    // test saves must never touch the user's real configuration
    const VrecordConfig originalConfig = m_config;
    VrecordConfig testConfig = originalConfig;
    testConfig.configPath = QDir(Platform::stateDir(m_backend.packageRoot())).filePath(QStringLiteral("VrecordQt6-selftest.conf"));
    QFile::remove(testConfig.configPath);
    m_config = testConfig;
    BackendController::setTestMode(true);
    BackendController::clearCaptured();

    refreshDeckLinkDevices();
    noHardware = m_deckLinkCombo->count() == 0 && qEnvironmentVariableIntValue("VRECORD_SELFTEST_ALLOW_NO_HARDWARE") == 1;
    check(QStringLiteral("Refresh Devices populates the card list"),
          m_deckLinkCombo->count() > 0,
          QStringLiteral("%1 devices").arg(m_deckLinkCombo->count()));

    // output Standard list: only modes the selected output device reports
    {
        updateOutputStandards();
        const QString device = m_videoOutputDeviceCombo->currentData().toString();
        const QStringList modes = m_outputModeCache.value(device);
        QStringList offered;
        QStringList unsupported;
        for (int i = 1; i < m_outputStandardCombo->count(); ++i) {
            const QString standard = m_outputStandardCombo->itemText(i);
            const QString code = VideoModes::forStandard(standard).formatCode;
            offered << code;
            if (!modes.isEmpty() && !modes.contains(code)) {
                unsupported << standard;
            }
        }
        check(QStringLiteral("Output Standard list hides modes the output device cannot play"),
              m_outputStandardCombo->itemText(0).startsWith(QStringLiteral("Auto")) && unsupported.isEmpty()
                  && (!modes.isEmpty() || m_outputStandardCombo->count() == VrecordOptions::standards().size() + 1),
              QStringLiteral("device=%1 card modes=%2 offered=%3%4")
                  .arg(device.isEmpty() ? QStringLiteral("(none)") : device, QString::number(modes.size()), offered.join(QLatin1Char(' ')),
                       unsupported.isEmpty() ? QString() : QStringLiteral(" unsupported: ") + unsupported.join(QStringLiteral(", "))));
    }
    // file playout cross conversion chains
    {
        using namespace PlayoutConversion;
        const auto src = [](int w, int h, int num, int den, const QString& field) {
            Source s;
            s.width = w; s.height = h; s.rateNum = num; s.rateDen = den; s.fieldOrder = field;
            return s;
        };
        const VideoMode pal = VideoModes::forStandard(QStringLiteral("PAL"));
        const VideoMode hp50 = VideoModes::forStandard(QStringLiteral("Hp50 - 1080p50"));
        const VideoMode hi50 = VideoModes::forStandard(QStringLiteral("Hi50 - 1080i50"));
        const VideoMode hi59 = VideoModes::forStandard(QStringLiteral("Hi59 - 1080i59.94"));
        // 1080i50 -> PAL 4:3: field-rate deinterlace, letterbox, re-interlace
        const QString hdToSd = buildFilter(src(1920, 1080, 25, 1, QStringLiteral("tff")), pal, 4.0 / 3.0, Scaling::Fit, RateMethod::Nearest);
        // 23.976p -> 1080p50: rate only
        const QString filmTo50 = buildFilter(src(1920, 1080, 24000, 1001, QString()), hp50, 16.0 / 9.0, Scaling::Fit, RateMethod::Nearest);
        // 59.94p -> 1080i50 blended: field-rate frames woven into fields
        const QString p59ToI50 = buildFilter(src(1920, 1080, 60000, 1001, QString()), hi50, 16.0 / 9.0, Scaling::Fit, RateMethod::Blend);
        // PAL file -> PAL: untouched apart from the field flag
        const QString palPass = buildFilter(src(720, 576, 25, 1, QStringLiteral("tff")), pal, 4.0 / 3.0, Scaling::Fit, RateMethod::Nearest);
        // 4:3 square-pixel 1440x1080 -> 1080i59.94: pillarbox, 25 -> 59.94 fields
        const QString pillar = buildFilter(src(1440, 1080, 25, 1, QString()), hi59, 16.0 / 9.0, Scaling::Fit, RateMethod::Nearest);
        const QString crop = buildFilter(src(1440, 1080, 25, 1, QString()), hi59, 16.0 / 9.0, Scaling::Fill, RateMethod::Nearest);
        check(QStringLiteral("Playout conversion: deinterlace, fit / fill, frame rate and re-interlace chains"),
              hdToSd == QStringLiteral("bwdif=mode=send_field:parity=tff:deint=all,scale=720:432,pad=720:576:0:72:black,setsar=16/15,"
                                       "interlace=scan=tff:lowpass=off,setfield=tff")
                  && filmTo50 == QStringLiteral("fps=50/1")
                  && p59ToI50 == QStringLiteral("framerate=fps=50/1,interlace=scan=tff:lowpass=linear,setfield=tff")
                  && palPass == QStringLiteral("setfield=tff")
                  && pillar == QStringLiteral("scale=1440:1080,pad=1920:1080:240:0:black,setsar=1,fps=60000/1001,"
                                              "interlace=scan=tff:lowpass=linear,setfield=tff")
                  && crop.startsWith(QStringLiteral("scale=1920:1440,crop=1920:1080:0:180,setsar=1,")),
              QStringList{hdToSd, filmTo50, p59ToI50, palPass, pillar, crop}.join(QStringLiteral(" | ")));
        // VBI pin mode rasters (720x608 / 720x512): SD, the 32 VBI rows above
        // the picture; played out as the picture (VBI rows cropped, fields kept)
        const VideoMode ntsc = VideoModes::forStandard(QStringLiteral("NTSC"));
        const QString pal608 = buildFilter(src(720, 608, 25, 1, QStringLiteral("tff")), pal, 4.0 / 3.0, Scaling::Fit, RateMethod::Nearest);
        const QString ntsc512 = buildFilter(src(720, 512, 30000, 1001, QStringLiteral("tff")), ntsc, 4.0 / 3.0, Scaling::Fit, RateMethod::Nearest);
        const VideoModes::SdRaster r608 = VideoModes::sdRaster(720, 608);
        const VideoModes::SdRaster r512 = VideoModes::sdRaster(720, 512);
        const VideoModes::SdRaster r576 = VideoModes::sdRaster(720, 576);
        check(QStringLiteral("VBI pin mode rasters: 720x608 / 720x512 are SD with 32 VBI rows; playout sends the picture"),
              r608.lines == 625 && r608.activeHeight == 576 && r608.vbiRows == 32
                  && r512.lines == 525 && r512.activeHeight == 480 && r512.vbiRows == 32
                  && r576.isValid() && !r576.hasVbi() && !VideoModes::sdRaster(1280, 608).isValid()
                  && VideoModes::isVbiSize(QStringLiteral("720x608")) && VideoModes::isVbiSize(QStringLiteral("704x512"))
                  && !VideoModes::isVbiSize(QStringLiteral("720x576")) && !VideoModes::isVbiSize(QStringLiteral("Auto"))
                  && VideoModes::activeHeight(720, 608) == 576 && VideoModes::activeHeight(1920, 1080) == 1080
                  && isSdRaster(720, 608) && isSdRaster(720, 512)
                  && pal608 == QStringLiteral("crop=720:576:0:32,setfield=tff")
                  && ntsc512.startsWith(QStringLiteral("crop=720:480:0:32,")),
              QStringList{pal608, ntsc512}.join(QStringLiteral(" | ")));
        // DeckLink VBI lines: three choices (Off, 1-30), off on a card that
        // does not take them; a line outside 1-30 is refused before the card
        {
            updateDeckVbiState();
            const QString device = m_deckLinkCombo->currentData().toString();
            bool supported = false;
            for (const DeckLinkDeviceInfo& info : std::as_const(m_devices)) {
                supported = supported || (info.ffmpegName == device && info.supportsVbiLineMapping);
            }
            bool choicesOk = m_deckVbiLineCombos.size() == 3;
            for (QComboBox* combo : std::as_const(m_deckVbiLineCombos)) {
                choicesOk = choicesOk && combo->count() == 31 && combo->itemText(0) == QStringLiteral("Off")
                            && combo->itemText(30) == QStringLiteral("30") && combo->isEnabled() == supported;
            }
            QString refused;
            const bool outOfRange = !DeckLinkDiscovery::holdVbiLines(QStringLiteral("no such card"), {{31, 0, 0}}, &refused)
                                    && refused.contains(QStringLiteral("1 to 30"));
            check(QStringLiteral("DeckLink VBI lines: Off / 1-30, enabled only on a card that takes them"),
                  choicesOk && outOfRange,
                  QStringLiteral("card=%1 supported=%2 note=%3 refused=%4")
                      .arg(device.isEmpty() ? QStringLiteral("(none)") : device, supported ? QStringLiteral("yes") : QStringLiteral("no"), m_deckVbiNote->text(), refused));
        }
        // the preview / scope crop (VideoModes::vbiCropFilter) through ffmpeg:
        // 608 -> 576 and 512 -> 480 from row 32, 576 untouched
        if (QFileInfo::exists(m_backend.ffmpegExecutable())) {
            QStringList sizes;
            for (const QString& size : {QStringLiteral("720x608"), QStringLiteral("720x512"), QStringLiteral("720x576")}) {
                QProcess ffmpeg;
                Platform::prepareChild(&ffmpeg);
                ffmpeg.setProcessChannelMode(QProcess::MergedChannels);
                ffmpeg.start(m_backend.ffmpegExecutable(),
                             {QStringLiteral("-hide_banner"), QStringLiteral("-nostdin"), QStringLiteral("-f"), QStringLiteral("lavfi"),
                              QStringLiteral("-i"), QStringLiteral("testsrc=size=%1:r=25").arg(size), QStringLiteral("-frames:v"), QStringLiteral("1"),
                              QStringLiteral("-vf"), VideoModes::vbiCropFilter() + QStringLiteral(",showinfo"), QStringLiteral("-f"), QStringLiteral("null"),
                              QStringLiteral("-")});
                ffmpeg.waitForFinished(20000);
                const QRegularExpression shown(QStringLiteral(" s:(\\d+x\\d+)"));
                const auto match = shown.match(QString::fromUtf8(ffmpeg.readAll()));
                sizes << (match.hasMatch() ? match.captured(1) : QStringLiteral("?"));
            }
            check(QStringLiteral("VBI crop filter (preview / scopes) through ffmpeg"),
                  sizes == QStringList{QStringLiteral("720x576"), QStringLiteral("720x480"), QStringLiteral("720x576")},
                  sizes.join(QStringLiteral(" ")));
        }
        // the scopes with a VBI raster's VBI rows (UVC_VBI_PREVIEW /
        // DECKLINK_VBI_PREVIEW on): the feed's filter through ffmpeg into a
        // ScopeFeed over TCP, as the preview sends it. PAL 608 and NTSC 512
        // keep every row (VBI rows red, picture black); shown without them,
        // the crop leaves the picture. Then on the NTSC frame: the waveform
        // monitor plots the VBI rows, the vectorscope's and the parade's
        // Active area leave them out and Full takes them, Video has the
        // preview's shape (4:3 picture + 32 rows: 450x360 in 640x360)
        if (QFileInfo::exists(m_backend.ffmpegExecutable())) {
            struct Case { int height, keptVbiRows, wantHeight, wantLines, wantVbi; bool wantTopRed; };
            const Case cases[] = {{608, 32, 608, 625, 32, true}, {512, 32, 512, 525, 32, true}, {608, 0, 576, 625, 0, false}};
            QStringList seen;
            bool feedOk = true;
            Scopes::Frame ntscVbi;
            for (const Case& c : cases) {
                const BackendController::ScopeFeedPlan plan = BackendController::scopeFeedPlan(720, c.height, 8, {}, c.keptVbiRows);
                ScopeFeed feed;
                Scopes::Frame frame;
                bool got = false;
                if (!plan.filter.isEmpty() && feed.startListening()) {
                    feed.expect(plan.width, plan.height, 720, plan.sourceHeight, 8, plan.vbiRows);
                    QProcess ffmpeg;
                    Platform::prepareChild(&ffmpeg);
                    ffmpeg.setProcessChannelMode(QProcess::MergedChannels);
                    ffmpeg.start(m_backend.ffmpegExecutable(),
                                 {QStringLiteral("-hide_banner"), QStringLiteral("-nostdin"), QStringLiteral("-loglevel"), QStringLiteral("error"),
                                  QStringLiteral("-f"), QStringLiteral("lavfi"), QStringLiteral("-i"),
                                  QStringLiteral("color=c=black:s=720x%1:r=25,drawbox=x=0:y=0:w=iw:h=32:color=red:t=fill").arg(c.height),
                                  QStringLiteral("-frames:v"), QStringLiteral("4"), QStringLiteral("-vf"), plan.filter, QStringLiteral("-an"),
                                  QStringLiteral("-f"), QStringLiteral("rawvideo"), QStringLiteral("-flush_packets"), QStringLiteral("1"), feed.url()});
                    ffmpeg.waitForFinished(20000);
                    QElapsedTimer waited;
                    waited.start();
                    quint64 sequence = 0;
                    while (!(got = feed.latest(&frame, &sequence)) && waited.elapsed() < 3000) {
                        QThread::msleep(20);
                    }
                }
                const int top = got ? frame.yLine(0)[360] : -1;
                const int row40 = got && frame.height > 40 ? frame.yLine(40)[360] : -1;
                const int last = got ? frame.yLine(frame.height - 1)[360] : -1;
                const bool topOk = c.wantTopRed ? (top >= 280 && top <= 380) : (top >= 56 && top <= 72);
                const bool ok = got && frame.height == c.wantHeight && frame.lines == c.wantLines && frame.vbiRows == c.wantVbi && topOk
                                && row40 >= 56 && row40 <= 72 && last >= 56 && last <= 72;
                feedOk = feedOk && ok;
                seen << QStringLiteral("720x%1 kept %2: %3x%4 lines %5 vbi %6, Y top %7 row 40 %8 last %9")
                            .arg(c.height).arg(c.keptVbiRows).arg(frame.width).arg(frame.height).arg(frame.lines).arg(frame.vbiRows)
                            .arg(top).arg(row40).arg(last);
                if (ok && c.height == 512) {
                    ntscVbi = frame;
                }
            }
            bool scopesOk = false;
            if (ntscVbi.isValid()) {
                // the same frame with black VBI rows: what the VBI rows add
                Scopes::Frame plain = ntscVbi;
                for (int line = 0; line < plain.vbiRows; ++line) {
                    std::fill_n(plain.y.begin() + qsizetype(line) * plain.width, plain.width, uint16_t(64));
                    std::fill_n(plain.cb.begin() + qsizetype(line) * (plain.width / 2), plain.width / 2, uint16_t(512));
                    std::fill_n(plain.cr.begin() + qsizetype(line) * (plain.width / 2), plain.width / 2, uint16_t(512));
                }
                const auto drawn = [this](const Scopes::Frame& frame, Scopes::Type type, bool full) {
                    Scopes::Settings settings;
                    settings.type = type;
                    settings.palette = palette();
                    settings.vecFullArea = full;
                    settings.paradeFullArea = full;
                    return Scopes::render(frame, settings, QSize(480, 360));
                };
                const bool waveform = drawn(ntscVbi, Scopes::Type::Waveform, false) != drawn(plain, Scopes::Type::Waveform, false);
                const bool vectorActive = drawn(ntscVbi, Scopes::Type::Vectorscope, false) == drawn(plain, Scopes::Type::Vectorscope, false);
                const bool vectorFull = drawn(ntscVbi, Scopes::Type::Vectorscope, true) != drawn(plain, Scopes::Type::Vectorscope, true);
                const bool paradeActive = drawn(ntscVbi, Scopes::Type::RgbParade, false) == drawn(plain, Scopes::Type::RgbParade, false);
                const bool paradeFull = drawn(ntscVbi, Scopes::Type::RgbParade, true) != drawn(plain, Scopes::Type::RgbParade, true);
                Scopes::Settings video;
                video.type = Scopes::Type::Video;
                const QSize videoSize = Scopes::render(ntscVbi, video, QSize(640, 360)).size();
                scopesOk = waveform && vectorActive && vectorFull && paradeActive && paradeFull && videoSize == QSize(450, 360);
                seen << QStringLiteral("waveform has VBI %1, vectorscope Active without %2 / Full with %3, parade Active without %4 / Full with %5, Video %6x%7")
                            .arg(waveform).arg(vectorActive).arg(vectorFull).arg(paradeActive).arg(paradeFull)
                            .arg(videoSize.width()).arg(videoSize.height());
            }
            check(QStringLiteral("Scopes with the VBI rows: the feed keeps 720x608 / 720x512 whole, the scopes read them"),
                  feedOk && scopesOk, seen.join(QStringLiteral(" | ")));
        }
        // the DeckLink VBI frame (ffmpeg-ma's vbi_frame, vrecord patch 0104):
        // the bundled ffmpeg-ma has the option, the rows per mode (32 PAL, 26
        // NTSC, none for HD or with the option off), and the frame's check box
        // is enabled only with an ffmpeg-ma that has it, or while it is ticked
        {
            const bool hasVbiFrame = m_backend.ffmpegHasDemuxerOption(QStringLiteral("decklink"), QStringLiteral("vbi_frame"));
            VrecordConfig on;
            on.setValue(QStringLiteral("DECKLINK_VBI_FRAME"), QStringLiteral("true"));
            VrecordConfig off;
            off.setValue(QStringLiteral("DECKLINK_VBI_FRAME"), QStringLiteral("false"));
            const bool rowsOk = VideoModes::deckLinkVbiRows(QStringLiteral("pal")) == 32 && VideoModes::deckLinkVbiRows(QStringLiteral("pal ")) == 32
                                && VideoModes::deckLinkVbiRows(QStringLiteral("ntsc")) == 26 && VideoModes::deckLinkVbiRows(QStringLiteral("Hi50")) == 0
                                && m_backend.deckLinkVbiRows(on, QStringLiteral("pal")) == (hasVbiFrame ? 32 : 0)
                                && m_backend.deckLinkVbiRows(on, QStringLiteral("ntsc")) == (hasVbiFrame ? 26 : 0)
                                && m_backend.deckLinkVbiRows(on, QStringLiteral("Hi50")) == 0
                                && m_backend.deckLinkVbiRows(off, QStringLiteral("pal")) == 0;
            updateDeckVbiState();
            check(QStringLiteral("DeckLink VBI frame: ffmpeg-ma's decklink input has vbi_frame (vrecord patch 0104)"), hasVbiFrame,
                  QDir::toNativeSeparators(m_backend.ffmpegExecutable()));
            check(QStringLiteral("DeckLink VBI frame: 32 rows PAL, 26 NTSC, none for HD; the check box follows ffmpeg-ma"),
                  rowsOk && m_deckVbiFrameCheck->isEnabled() == (hasVbiFrame || m_deckVbiFrameCheck->isChecked()),
                  QStringLiteral("enabled=%1 note=%2").arg(m_deckVbiFrameCheck->isEnabled() ? QStringLiteral("yes") : QStringLiteral("no"),
                                                           m_deckVbiFrameNote->text()));
        }
        // its preview / scope / relay crop (VideoModes::deckLinkVbiCropFilter)
        // through ffmpeg: the VBI rows drawn white and the picture's first
        // two rows grey, so the crop must keep the grey (YMAX ~126) and drop
        // the white (YMAX 235); a frame without VBI rows stays as it is
        if (QFileInfo::exists(m_backend.ffmpegExecutable())) {
            QStringList results2;
            bool cropOk = true;
            struct Case { int width, height, vbiRows, wantHeight; bool cropped; };
            for (const Case& c : {Case{720, 608, 32, 576, true}, Case{720, 512, 26, 486, true},
                                  Case{720, 576, 32, 576, false}, Case{720, 486, 26, 486, false}}) {
                QProcess ffmpeg;
                Platform::prepareChild(&ffmpeg);
                ffmpeg.setProcessChannelMode(QProcess::MergedChannels);
                const QString draw = QStringLiteral("format=yuv422p,drawbox=x=0:y=0:w=iw:h=%1:color=white:t=fill,drawbox=x=0:y=%1:w=iw:h=2:color=gray:t=fill")
                                         .arg(c.vbiRows);
                ffmpeg.start(m_backend.ffmpegExecutable(),
                             {QStringLiteral("-hide_banner"), QStringLiteral("-nostdin"), QStringLiteral("-f"), QStringLiteral("lavfi"),
                              QStringLiteral("-i"), QStringLiteral("color=black:size=%1x%2:r=25").arg(c.width).arg(c.height),
                              QStringLiteral("-frames:v"), QStringLiteral("1"),
                              QStringLiteral("-vf"), QStringLiteral("%1,%2,signalstats,metadata=mode=print:key=lavfi.signalstats.YMAX,showinfo")
                                                         .arg(draw, VideoModes::deckLinkVbiCropFilter()),
                              QStringLiteral("-f"), QStringLiteral("null"), QStringLiteral("-")});
                ffmpeg.waitForFinished(20000);
                const QString log = QString::fromUtf8(ffmpeg.readAll());
                const auto size = QRegularExpression(QStringLiteral(" s:(\\d+)x(\\d+)")).match(log);
                const auto ymax = QRegularExpression(QStringLiteral("lavfi\\.signalstats\\.YMAX=(\\d+)")).match(log);
                const int height = size.hasMatch() ? size.captured(2).toInt() : 0;
                const int y = ymax.hasMatch() ? ymax.captured(1).toInt() : -1;
                const bool ok = height == c.wantHeight && (c.cropped ? (y > 90 && y < 200) : y >= 230);
                cropOk = cropOk && ok;
                results2 << QStringLiteral("%1x%2 -> %3 (YMAX %4)").arg(c.width).arg(c.height).arg(height).arg(y);
            }
            check(QStringLiteral("DeckLink VBI frame crop (preview / scopes / relay) through ffmpeg"), cropOk, results2.join(QStringLiteral(", ")));
        }
    }
    // UVC: DirectShow / V4L2 / AVFoundation listings parse, the choices follow
    // the device, and the capture input is built for each system
    {
        QList<Uvc::Device> dsVideo;
        QList<Uvc::Device> dsAudio;
        Uvc::parseDshowDevices(QStringLiteral("[in#0 @ 0x1] \"USB Video\" (video)\n"
                                              "[in#0 @ 0x1]   Alternative name \"@device_pnp_\\\\?\\usb#vid_534d\"\n"
                                              "[in#0 @ 0x1] \"Digital Audio Interface (USB Digital Audio)\" (audio)\n"
                                              "[in#0 @ 0x1] \"Blackmagic WDM Capture\" (audio, video)\n"),
                               &dsVideo, &dsAudio);
        const QList<Uvc::Mode> dsModes = Uvc::parseDshowModes(QStringLiteral(
            "[in#0 @ 0x1]   vcodec=mjpeg  min s=1920x1080 fps=5 max s=1920x1080 fps=60.0002\n"
            "[in#0 @ 0x1]   pixel_format=yuyv422  min s=720x576 fps=25 max s=720x576 fps=25\n"
            "[in#0 @ 0x1]   pixel_format=yuyv422  min s=1920x1080 fps=5 max s=1920x1080 fps=5\n"));
        const QList<Uvc::Device> v4l2 = Uvc::parseSources(QStringLiteral("Auto-detected sources for v4l2:\n  /dev/video0 [USB Video: USB Video]\n"));
        // ffmpeg 7+: header names the aliases, entries end in the media types
        const QList<Uvc::Device> v4l2New = Uvc::parseSources(QStringLiteral(
            "Auto-detected sources for video4linux2,v4l2:\n  /dev/video2 [GV-USB2] (none)\n  /dev/video0 [Hagibis: Hagibis] (none)\n"));
        const QList<Uvc::Device> alsa = Uvc::parseSources(QStringLiteral("Auto-detected sources for alsa:\n* hw:CARD=MS2109,DEV=0 [MS2109, USB Audio]\n"));
        const QList<Uvc::Mode> v4l2Modes = Uvc::parseV4l2Modes(QStringLiteral(
            "[video4linux2,v4l2 @ 0x1] Raw       :     yuyv422 :           YUYV 4:2:2 : 720x576 1280x720\n"
            "[video4linux2,v4l2 @ 0x1] Compressed:       mjpeg :          Motion-JPEG : 1920x1080 1280x720\n"));
        QList<Uvc::Device> avVideo;
        QList<Uvc::Device> avAudio;
        Uvc::parseAvfDevices(QStringLiteral("[AVFoundation indev @ 0x1] AVFoundation video devices:\n"
                                            "[AVFoundation indev @ 0x1] [0] USB Video\n"
                                            "[AVFoundation indev @ 0x1] [1] Capture screen 0\n"
                                            "[AVFoundation indev @ 0x1] AVFoundation audio devices:\n"
                                            "[AVFoundation indev @ 0x1] [0] USB Digital Audio\n"),
                             &avVideo, &avAudio);
        const QList<Uvc::Mode> avModes = Uvc::parseAvfModes(QStringLiteral("[avfoundation @ 0x1]   1920x1080@[60.000000 60.000000]fps\n"
                                                                           "[avfoundation @ 0x1]   720x480@[29.970030 29.970030]fps\n"));
        const QStringList rates = Uvc::rateChoices(dsModes, QStringLiteral("mjpeg"), QStringLiteral("1920x1080"));
        const QStringList avFormats = Uvc::parseAvfPixelFormats(QStringLiteral(
            "[avfoundation @ 0x1] Selected pixel format (yuv420p10le) is not supported by the input device.\n"
            "[avfoundation @ 0x1] Supported pixel formats:\n"
            "[avfoundation @ 0x1]   uyvy422\n"
            "[avfoundation @ 0x1]   yuyv422\n"
            "[avfoundation @ 0x1] Overriding selected pixel format to use uyvy422 instead.\n"));
        const QList<Uvc::Device> alsaAll = Uvc::parseSources(QStringLiteral(
            "Auto-detected sources for alsa:\n  default [Default ALSA Output]\n  front:CARD=MS2109,DEV=0 [MS2109, Front output]\n"
            "  hw:CARD=MS2109,DEV=0 [MS2109, USB Audio]\n  plughw:CARD=MS2109,DEV=0 [MS2109, USB Audio]\n  dmix:CARD=MS2109,DEV=0 [MS2109]\n"));
        const QList<Uvc::Device> alsaKept = Uvc::captureAlsaDevices(alsaAll);
        const bool platformOk = avFormats == QStringList{QStringLiteral("uyvy422"), QStringLiteral("yuyv422")}
                                && alsaAll.size() == 5 && alsaKept.size() == 3
                                && !Uvc::autoAllowed(Uvc::Api::AvFoundation, avModes) && Uvc::autoAllowed(Uvc::Api::DShow, dsModes)
                                && Uvc::withoutAuto(Uvc::sizeChoices(avModes, Uvc::kAuto)).first() == QStringLiteral("1920x1080");
        Uvc::Settings ds;
        ds.videoDevice = QStringLiteral("USB Video");
        ds.audioDevice = QStringLiteral("Digital Audio Interface (USB Digital Audio)");
        ds.format = QStringLiteral("mjpeg");
        ds.size = QStringLiteral("1920x1080");
        ds.rate = QStringLiteral("59.94");
        int dsAudioInput = -2;
        const QString dsArgs = Uvc::inputArguments(Uvc::Api::DShow, ds, &dsAudioInput).join(QLatin1Char(' '));
        Uvc::Settings lx;
        lx.videoDevice = QStringLiteral("/dev/video0");
        lx.audioDevice = QStringLiteral("hw:CARD=MS2109,DEV=0");
        lx.format = QStringLiteral("yuyv422");
        int lxAudioInput = -2;
        const QString lxArgs = Uvc::inputArguments(Uvc::Api::V4l2, lx, &lxAudioInput).join(QLatin1Char(' '));
        Uvc::Settings mac;
        mac.videoDevice = QStringLiteral("USB Video");
        int macAudioInput = -2;
        const QString macArgs = Uvc::inputArguments(Uvc::Api::AvFoundation, mac, &macAudioInput).join(QLatin1Char(' '));
        const bool listsOk = dsVideo.size() == 2 && dsAudio.size() == 2 && dsVideo.at(1).id == QStringLiteral("Blackmagic WDM Capture")
                             && dsModes.size() == 3 && v4l2.size() == 1 && v4l2.first().id == QStringLiteral("/dev/video0")
                             && v4l2New.size() == 2 && v4l2New.first().id == QStringLiteral("/dev/video2")
                             && v4l2New.first().name == QStringLiteral("GV-USB2 (/dev/video2)")
                             && alsa.size() == 1 && alsa.first().id == QStringLiteral("hw:CARD=MS2109,DEV=0")
                             && v4l2Modes.size() == 4 && avVideo.size() == 1 && avAudio.size() == 1 && avModes.size() == 2;
        const bool choicesOk = Uvc::formatChoices(dsModes) == QStringList{Uvc::kAuto, QStringLiteral("mjpeg"), QStringLiteral("yuyv422")}
                               && Uvc::sizeChoices(dsModes, QStringLiteral("yuyv422")) == QStringList{Uvc::kAuto, QStringLiteral("1920x1080"), QStringLiteral("720x576")}
                               && rates.contains(QStringLiteral("59.94")) && rates.contains(QStringLiteral("25"))
                               && Uvc::rateChoices(dsModes, QStringLiteral("yuyv422"), QStringLiteral("720x576")) == QStringList{Uvc::kAuto, QStringLiteral("25")}
                               // choosing a video device picks its own audio device
                               && [] {
                                      const QList<Uvc::Device> audio{
                                          {QStringLiteral("Blackmagic WDM Capture"), QStringLiteral("Blackmagic WDM Capture")},
                                          {QStringLiteral("GV-USB2 Audio"), QStringLiteral("GV-USB2 Audio")},
                                          {QStringLiteral("HDMI (Elgato HD60 X)"), QStringLiteral("HDMI (Elgato HD60 X)")},
                                          {QStringLiteral("IN 1-2 (BEHRINGER UMC 404HD 192k)"), QStringLiteral("IN 1-2 (BEHRINGER UMC 404HD 192k)")}};
                                      return Uvc::pairedAudioDevice(QStringLiteral("GV-USB2"), audio) == QStringLiteral("GV-USB2 Audio")
                                             && Uvc::pairedAudioDevice(QStringLiteral("GV-USB2 Composite"), audio) == QStringLiteral("GV-USB2 Audio")
                                             && Uvc::pairedAudioDevice(QStringLiteral("GV-USB2 S-Video"), audio) == QStringLiteral("GV-USB2 Audio")
                                             && Uvc::pairedAudioDevice(QStringLiteral("Blackmagic WDM Capture"), audio) == QStringLiteral("Blackmagic WDM Capture")
                                             && Uvc::pairedAudioDevice(QStringLiteral("Elgato HD60 X"), audio) == QStringLiteral("HDMI (Elgato HD60 X)")
                                             && Uvc::pairedAudioDevice(QStringLiteral("USB Video"), audio).isEmpty()
                                             && Uvc::pairedAudioDevice(QStringLiteral("OBS Virtual Camera"), audio).isEmpty();
                                  }();
        const bool argsOk = dsArgs == QStringLiteral("-f dshow -rtbufsize 1024M -thread_queue_size 1024 -vcodec mjpeg -video_size 1920x1080 "
                                                     "-framerate 60000/1001 -i video=USB Video:audio=Digital Audio Interface (USB Digital Audio)")
                            && dsAudioInput == 0
                            && lxArgs == QStringLiteral("-f v4l2 -thread_queue_size 1024 -input_format yuyv422 -i /dev/video0 "
                                                        "-f alsa -thread_queue_size 1024 -i hw:CARD=MS2109,DEV=0")
                            && lxAudioInput == 1
                            && macArgs == QStringLiteral("-f avfoundation -thread_queue_size 1024 -i USB Video:none") && macAudioInput == -1;
        // the real listing on this system (a runner may have no device: the
        // check is that ffmpeg's listing runs and parses, not a count)
        QList<Uvc::Device> sysVideo;
        QList<Uvc::Device> sysAudio;
        QString listError;
        const bool listed = m_backend.listUvcDevices(&sysVideo, &sysAudio, &listError);
        QStringList sysNames;
        for (const Uvc::Device& device : sysVideo) {
            sysNames << device.name;
        }
        // the bundled ffmpeg has this system's capture input (dshow / v4l2 /
        // avfoundation); ALSA audio on Linux is reported
        const QString devices = m_backend.ffmpegDeviceList();
        const QString inputName = Uvc::currentApi() == Uvc::Api::DShow ? QStringLiteral("dshow")
                                  : Uvc::currentApi() == Uvc::Api::AvFoundation ? QStringLiteral("avfoundation")
                                                                                 : QStringLiteral("v4l2");
        // ffmpeg -devices names some inputs with aliases: "video4linux2,v4l2"
        const auto hasInput = [&devices](const QString& name) {
            return QRegularExpression(QStringLiteral("^\\s*D\\S*\\s+(?:\\S+,)?%1[\\s,]").arg(name), QRegularExpression::MultilineOption)
                .match(devices).hasMatch();
        };
        if (devices.isEmpty() && qEnvironmentVariableIntValue("VRECORD_SELFTEST_ALLOW_NO_HARDWARE") == 1) {
            // a source checkout without the package's tools (CI): nothing to ask
            results << QStringLiteral("SKIP: ffmpeg has the %1 capture input for UVC devices (no ffmpeg-ma found - CI mode)").arg(inputName);
            results << QStringLiteral("SKIP: UVC devices listed through %1 (no ffmpeg-ma found - CI mode)").arg(Uvc::apiName(Uvc::currentApi()));
        } else {
            // a failure names the ffmpeg it ran and what that printed (a tool
            // that does not start answers with a loader error, not a list)
            const bool hasCapture = hasInput(inputName);
            check(QStringLiteral("ffmpeg has the %1 capture input for UVC devices").arg(inputName), hasCapture,
                  !hasCapture ? QStringLiteral("%1 -devices: %2").arg(QDir::toNativeSeparators(m_backend.ffmpegExecutable()),
                                                                      devices.simplified().left(400))
                  : Uvc::currentApi() == Uvc::Api::V4l2
                      ? QStringLiteral("alsa audio: %1").arg(hasInput(QStringLiteral("alsa")) ? QStringLiteral("yes") : QStringLiteral("NO - only silent tracks"))
                      : QString());
            check(QStringLiteral("UVC devices listed through %1").arg(Uvc::apiName(Uvc::currentApi())), listed,
                  listed ? QStringLiteral("%1 video (%2), %3 audio").arg(sysVideo.size()).arg(sysNames.join(QStringLiteral(", "))).arg(sysAudio.size())
                         : listError);
        }
        // field order from the picture: idet's metadata lines, voted
        {
            const auto votes = [](const QByteArray& verdict, int determined, int undetermined) {
                QByteArray found;
                for (int i = 0; i < determined + undetermined; ++i) {
                    for (const QByteArray& line : {QByteArray("frame:") + QByteArray::number(i) + "    pts:0      pts_time:0",
                                                   QByteArray("lavfi.idet.single.current_frame=") + (i < determined ? verdict : QByteArray("undetermined"))}) {
                        if (const char v = Uvc::idetVerdict(line)) {
                            found.append(v);
                        }
                    }
                }
                return found;
            };
            QByteArray mixed = votes("tff", 60, 0) + votes("bff", 40, 0);
            const bool fieldsOk = Uvc::fieldOrderFromVotes(votes("bff", 100, 20)) == QStringLiteral("bff")
                && Uvc::fieldOrderFromVotes(votes("tff", 100, 400)) == QStringLiteral("tff")
                && Uvc::fieldOrderFromVotes(votes("progressive", 80, 0)) == QStringLiteral("prog")
                && Uvc::fieldOrderFromVotes(votes("bff", 7, 195)).isEmpty()   // a still picture: no verdict
                && Uvc::fieldOrderFromVotes(mixed).isEmpty();
            check(QStringLiteral("UVC field order: idet votes decide only when clear"), fieldsOk,
                  QStringLiteral("bff=%1 still=%2").arg(Uvc::fieldOrderFromVotes(votes("bff", 100, 20)), Uvc::fieldOrderFromVotes(votes("bff", 7, 195))));
        }
        check(QStringLiteral("UVC input: DirectShow / V4L2 / AVFoundation listings, mode choices and capture arguments"),
              listsOk && choicesOk && argsOk && platformOk,
              QStringLiteral("lists=%1 choices=%2 args=%3 platform=%4 | %5 | %6 | %7")
                  .arg(int(listsOk)).arg(int(choicesOk)).arg(int(argsOk)).arg(int(platformOk)).arg(dsArgs, lxArgs, macArgs));
        // the GV-USB2 direct (macOS): gvusb2-capture's live stream into ffmpeg
        {
            Uvc::Settings gv;
            gv.videoDevice = Uvc::kGvusb2Video;
            gv.audioDevice = Uvc::kGvusb2Audio;
            int gvAudioInput = -2;
            const QString gvInput = Uvc::inputArguments(Uvc::Api::AvFoundation, gv, &gvAudioInput).join(QLatin1Char(' '));
            const QString gvCapture = Uvc::gvusb2CaptureArguments(gv.audioDevice, Uvc::kAuto, Uvc::kAuto, QStringLiteral("-")).join(QLatin1Char(' '));
            const QString gvNtsc = Uvc::gvusb2CaptureArguments(QString(), QStringLiteral("720x480"), Uvc::kAuto, QStringLiteral("-")).join(QLatin1Char(' '));
            const QString gvPalVbi = Uvc::gvusb2CaptureArguments(gv.audioDevice, QStringLiteral("720x608"), Uvc::kAuto, QStringLiteral("-")).join(QLatin1Char(' '));
            int otherAudioInput = -2;
            const QString gvOther = Uvc::gvusb2InputArguments(Uvc::Api::AvFoundation, QStringLiteral("USB Digital Audio"), QStringLiteral("pipe:0"),
                                                              &otherAudioInput).join(QLatin1Char(' '));
            QList<Uvc::Device> gvAudio{Uvc::gvusb2AudioDevice(), {QStringLiteral("USB Digital Audio"), QStringLiteral("USB Digital Audio")}};
            const QList<Uvc::Mode> gvModes = Uvc::gvusb2Modes();
            const bool gvOk = gvInput == QStringLiteral("-f matroska -thread_queue_size 1024 -i pipe:0") && gvAudioInput == 0
                              && gvCapture == QStringLiteral("--mkv --stats-interval 0 -o -")
                              && gvNtsc == QStringLiteral("--mkv --stats-interval 0 --standard ntsc --no-audio -o -")
                              && gvPalVbi == QStringLiteral("--mkv --stats-interval 0 --standard pal --vbi -o -")
                              && Uvc::gvusb2Standard(QStringLiteral("720x512"), Uvc::kAuto) == QStringLiteral("ntsc")
                              && gvOther == QStringLiteral("-f matroska -thread_queue_size 1024 -i pipe:0 -f avfoundation -thread_queue_size 1024 "
                                                           "-i none:USB Digital Audio")
                              && otherAudioInput == 1
                              && Uvc::gvusb2VideoDevices().size() == 1
                              && Uvc::pairedAudioDevice(Uvc::gvusb2VideoDevices().first().name, gvAudio) == Uvc::kGvusb2Audio
                              && Uvc::isGvusb2Direct(gv.videoDevice) && !Uvc::isGvusb2Direct(Uvc::kGvusb2Audio)
                              && Uvc::currentDeviceId(QStringLiteral("gvusb2:svideo")) == Uvc::kGvusb2Video
                              && Uvc::currentDeviceId(QStringLiteral("USB Video")) == QStringLiteral("USB Video")
                              && Uvc::autoAllowed(Uvc::Api::AvFoundation, gvModes, gv.videoDevice)
                              && Uvc::sizeChoices(gvModes, Uvc::kAuto)
                                     == QStringList{Uvc::kAuto, QStringLiteral("720x608"), QStringLiteral("720x576"), QStringLiteral("720x512"),
                                                    QStringLiteral("720x480")}
                              && Uvc::rateChoices(gvModes, Uvc::kAuto, QStringLiteral("720x608"), gv.videoDevice) == QStringList{Uvc::kAuto, QStringLiteral("25")}
                              && Uvc::rateChoices(gvModes, Uvc::kAuto, QStringLiteral("720x480"), gv.videoDevice) == QStringList{Uvc::kAuto, QStringLiteral("29.97")}
                              && Uvc::rateChoices(gvModes, Uvc::kAuto, Uvc::kAuto, gv.videoDevice)
                                     == QStringList{Uvc::kAuto, QStringLiteral("29.97"), QStringLiteral("25")};
            check(QStringLiteral("UVC input: GV-USB2 direct - gvusb2-capture stream, ffmpeg input, audio pairing and modes"), gvOk,
                  QStringLiteral("%1 | %2 | %3 | %4").arg(gvCapture, gvInput, gvNtsc, gvOther));
#ifdef Q_OS_MACOS
            // the tool itself, when this package has it (it lists the sticks
            // plugged in without opening one)
            const QString tool = m_backend.gvusb2CapturePath();
            if (tool.isEmpty()) {
                results << QStringLiteral("SKIP: GV-USB2 direct: gvusb2-capture not found among the tools");
            } else {
                check(QStringLiteral("GV-USB2 direct: gvusb2-capture runs"), true,
                      QStringLiteral("%1, %2 stick(s) plugged in").arg(QDir::toNativeSeparators(tool)).arg(m_backend.gvusb2DirectCount()));
            }
            // its Device controls: a panel on the files it shares with
            // gvusb2-capture, in a folder of the test's own (not the user's
            // settings): the controls written, a capture's status read
            {
                QTemporaryDir sharedDir;
                const bool hadShared = qEnvironmentVariableIsSet("GVUSB2_SHARED_DIR");
                const QByteArray oldShared = qgetenv("GVUSB2_SHARED_DIR");
                qputenv("GVUSB2_SHARED_DIR", sharedDir.path().toLocal8Bit());
                UvcControls probe;
                probe.setDevice(Uvc::kGvusb2Video);
                const QStringList before = probe.describeControls();
                QString setError;
                const bool setOk = probe.setControlByName(QStringLiteral("brightness"), QStringLiteral("180"), &setError)
                                   && probe.setControlByName(QStringLiteral("input"), QStringLiteral("S-Video"), &setError);
                QFile controlsFile(sharedDir.filePath(QStringLiteral("controls")));
                const QString written = controlsFile.open(QIODevice::ReadOnly) ? QString::fromUtf8(controlsFile.readAll()) : QString();
                controlsFile.close();
                QString stdError;
                const bool stdRefused = !probe.setControlByName(QStringLiteral("standard"), QStringLiteral("PAL"), &stdError);
                // a capture in PAL, from an NTSC source
                QFile statusFile(sharedDir.filePath(QStringLiteral("status")));
                if (statusFile.open(QIODevice::WriteOnly)) {
                    statusFile.write(QStringLiteral("time_ms=%1\npid=%2\nstreaming=1\nstandard=pal\ninput=svideo\npresent=1\nlocked=1\n"
                                                    "is50hz=0\nraw=0x68\nframes=250\nmissing=0\n")
                                         .arg(QDateTime::currentMSecsSinceEpoch())
                                         .arg(QCoreApplication::applicationPid())
                                         .toUtf8());
                    statusFile.close();
                }
                const int detected = probe.detectedLines();
                const int current = probe.currentLines();
                const QStringList during = probe.describeControls();
                probe.resetToDefaults();
                const Uvc::Gvusb2Controls reset = Uvc::gvusb2LoadControls();
                const QString holder = Uvc::deviceHolder(Uvc::kGvusb2Video);   // this process: no other holder
                if (hadShared) {
                    qputenv("GVUSB2_SHARED_DIR", oldShared);
                } else {
                    qunsetenv("GVUSB2_SHARED_DIR");
                }
                const bool panelOk = before.contains(QStringLiteral("input=Composite  (Composite | S-Video)"))
                                     && before.contains(QStringLiteral("standard=  (NTSC | PAL)"))
                                     && before.contains(QStringLiteral("brightness=128  (0..255 step 1, default 128)"))
                                     && before.contains(QStringLiteral("contrast=100  (0..255 step 1, default 100)"))
                                     && before.contains(QStringLiteral("sharpness=0  (0..15 step 1, default 0)"))
                                     && before.filter(QStringLiteral("signal: Signal shown while the GV-USB2 captures")).size() == 1
                                     && setOk && written.contains(QStringLiteral("input=svideo\n")) && written.contains(QStringLiteral("brightness=180\n"))
                                     && written.contains(QStringLiteral("contrast=100\n")) && stdRefused
                                     && detected == 525 && current == 625
                                     && during.contains(QStringLiteral("standard=PAL  (NTSC | PAL)"))
                                     && during.contains(QStringLiteral("signal: Signal locked on S-Video - capturing PAL (the source is NTSC)"))
                                     && during.contains(QStringLiteral("input=S-Video  (Composite | S-Video)"))
                                     && reset.values[0] == 128 && reset.svideo && holder.isEmpty()
                                     && probe.fieldOrder() == QStringLiteral("tff");
                check(QStringLiteral("UVC device controls: GV-USB2 direct - panel on the shared controls and status files"), panelOk,
                      QStringLiteral("before: %1 | set: %2 | written: %3 | standard: %4 | lines %5/%6 | during: %7")
                          .arg(before.join(QStringLiteral("; ")), setOk ? QStringLiteral("ok") : setError,
                               QString(written).replace(QLatin1Char('\n'), QLatin1Char(' ')), stdError)
                          .arg(detected)
                          .arg(current)
                          .arg(during.join(QStringLiteral("; "))));
            }
#endif
        }
    }
    // AJA cards: the AJA tab offers the shell's AJA_*_OPTIONS, the helper's
    // listing parses and the choices map to its arguments; the packaged
    // vrecord-aja runs - its simulated card listed, its input read and ten
    // frames captured and read back (no card needed)
    {
        QFile script(QDir(m_backend.packageRoot()).filePath(QStringLiteral("vrecord")));
        const QString scriptText = script.open(QIODevice::ReadOnly | QIODevice::Text) ? QString::fromUtf8(script.readAll()) : QString();
        const auto shellArray = [&scriptText](const QString& name) {
            QStringList values;
            const QRegularExpression line(QStringLiteral("^%1=\\((.*)\\)$").arg(name), QRegularExpression::MultilineOption);
            const QRegularExpressionMatch match = line.match(scriptText);
            static const QRegularExpression quoted(QStringLiteral("\"([^\"]*)\""));
            for (auto it = quoted.globalMatch(match.captured(1)); match.hasMatch() && it.hasNext();) {
                values << it.next().captured(1);
            }
            return values;
        };
        const bool listsOk = shellArray(QStringLiteral("AJA_VIDEO_INPUT_OPTIONS")) == VrecordOptions::ajaVideoInputs()
                             && shellArray(QStringLiteral("AJA_AUDIO_INPUT_OPTIONS")) == VrecordOptions::ajaAudioInputs()
                             && shellArray(QStringLiteral("AJA_NTSC_SETUP_OPTIONS")) == VrecordOptions::ajaNtscSetups()
                             && shellArray(QStringLiteral("AJA_COMPONENT_LEVELS_OPTIONS")) == VrecordOptions::ajaComponentLevels();
        const QList<Aja::Card> parsed = Aja::parseList(QByteArrayLiteral(
            "{\"helper\":\"1.0.0\",\"sdk\":\"18.0.0\",\"devices\":[{\"index\":0,\"spec\":\"00T12345\",\"name\":\"Kona5 - 0\","
            "\"model\":\"Kona5\",\"serial\":\"00T12345\",\"driver\":\"17.1.0\",\"capture\":true,\"inputs\":[\"SDI1\",\"SDI2\",\"HDMI1\"],"
            "\"audio\":[\"embedded\",\"hdmi\",\"aes\"],\"maxChannels\":16,\"pixelFormats\":[\"v210\",\"uyvy\"]}]}"));
        const bool parseOk = parsed.size() == 1 && parsed.first().spec == QStringLiteral("00T12345") && parsed.first().canCapture
                             && Aja::hasInput(parsed.first(), QStringLiteral("SDI 2")) && !Aja::hasInput(parsed.first(), QStringLiteral("Composite"))
                             && Aja::hasAudio(parsed.first(), QStringLiteral("AES/EBU")) && !Aja::hasAudio(parsed.first(), QStringLiteral("Analog"))
                             && Aja::hasAudio(parsed.first(), QStringLiteral("Auto"))
                             && Aja::describeInputs(parsed.first().inputs) == QStringLiteral("SDI 1, SDI 2, HDMI 1");
        const bool mapOk = Aja::helperAudio(QStringLiteral("AES/EBU")) == QStringLiteral("aes") && Aja::helperAudio(QStringLiteral("Auto")) == QStringLiteral("auto")
                           && Aja::helperSetup(QStringLiteral("0 IRE (Japan)")) == QStringLiteral("0")
                           && Aja::helperSetup(QStringLiteral("7.5 IRE (US)")) == QStringLiteral("7.5")
                           && Aja::helperComponent(QStringLiteral("Betacam")) == QStringLiteral("beta")
                           && Aja::helperComponent(QStringLiteral("SMPTE")) == QStringLiteral("smpte");
        check(QStringLiteral("AJA cards: the AJA tab's choices are the shell's, the helper's listing parses, the choices map to its arguments"),
              listsOk && parseOk && mapOk, QStringLiteral("lists=%1 parse=%2 map=%3").arg(int(listsOk)).arg(int(parseOk)).arg(int(mapOk)));

        const QString tool = m_backend.ajaHelperPath();
        if (tool.isEmpty()) {
            results << QStringLiteral("SKIP: AJA cards: vrecord-aja not found among the tools");
        } else {
            // the simulated card, in PAL, at full speed
            const QStringList simVariables{QStringLiteral("VRECORD_AJA_SIMULATE"), QStringLiteral("VRECORD_AJA_SIM_STANDARD"),
                                           QStringLiteral("VRECORD_AJA_SIM_FAST"), QStringLiteral("VRECORD_AJA_SIM_STANDARD_FILE")};
            QHash<QString, QByteArray> kept;
            for (const QString& name : simVariables) {
                if (qEnvironmentVariableIsSet(name.toLatin1().constData())) {
                    kept.insert(name, qgetenv(name.toLatin1().constData()));
                }
            }
            qputenv("VRECORD_AJA_SIMULATE", "1");
            qputenv("VRECORD_AJA_SIM_STANDARD", "pal");
            qputenv("VRECORD_AJA_SIM_FAST", "1");
            qunsetenv("VRECORD_AJA_SIM_STANDARD_FILE");
            QList<Aja::Card> cards;
            QString sdk;
            QString listError;
            const bool listed = m_backend.listAjaCards(&cards, &sdk, &listError);
            const bool simListed = std::any_of(cards.cbegin(), cards.cend(), [](const Aja::Card& card) { return card.spec == QStringLiteral("sim"); });
            VrecordConfig probeConfig;
            probeConfig.setValue(QStringLiteral("AJA_DEVICE_CHOICE"), QStringLiteral("sim"));
            probeConfig.setValue(QStringLiteral("AJA_VIDEO_INPUT_CHOICE"), QStringLiteral("SDI 1"));
            QString detectError;
            const QString detected = m_backend.detectAjaInput(probeConfig, &detectError);
            QTemporaryDir captureDir;
            const QString captureFile = captureDir.filePath(QStringLiteral("aja-sim.mkv"));
            QProcess capture;
            Platform::prepareChild(&capture);
            capture.start(tool, {QStringLiteral("--capture"), QStringLiteral("--device"), QStringLiteral("sim"), QStringLiteral("--standard"),
                                 QStringLiteral("ntsc"), QStringLiteral("--frames"), QStringLiteral("10"), QStringLiteral("-o"), captureFile});
            const bool captured = capture.waitForFinished(20000) && capture.exitStatus() == QProcess::NormalExit && capture.exitCode() == 0;
            if (capture.state() != QProcess::NotRunning) {
                capture.kill();
                capture.waitForFinished(2000);
            }
            for (const QString& name : simVariables) {
                if (kept.contains(name)) {
                    qputenv(name.toLatin1().constData(), kept.value(name));
                } else {
                    qunsetenv(name.toLatin1().constData());
                }
            }
            QString readBack;
            if (captured && QFileInfo::exists(m_backend.ffprobeExecutable())) {
                QProcess probe;
                Platform::prepareChild(&probe);
                probe.setProcessChannelMode(QProcess::MergedChannels);
                probe.start(m_backend.ffprobeExecutable(), {QStringLiteral("-v"), QStringLiteral("error"), QStringLiteral("-count_frames"),
                                                            QStringLiteral("-select_streams"), QStringLiteral("v:0"), QStringLiteral("-show_entries"),
                                                            QStringLiteral("stream=width,height,nb_read_frames"), QStringLiteral("-of"),
                                                            QStringLiteral("default=nw=1"), captureFile});
                probe.waitForFinished(20000);
                readBack = QString::fromUtf8(probe.readAll()).simplified();
            }
            const bool readOk = readBack == QStringLiteral("width=720 height=486 nb_read_frames=10")
                                || (captured && !QFileInfo::exists(m_backend.ffprobeExecutable()));
            check(QStringLiteral("AJA cards: vrecord-aja runs - simulated card listed, its input read, a capture read back"),
                  listed && simListed && detected == QStringLiteral("pal") && captured && readOk,
                  QStringLiteral("%1, NTV2 SDK %2, %3 card(s) listed%4; input %5; capture %6; %7")
                      .arg(QDir::toNativeSeparators(tool), sdk.isEmpty() ? QStringLiteral("?") : sdk)
                      .arg(cards.size())
                      .arg(listed ? QString() : QStringLiteral(" (%1)").arg(listError))
                      .arg(detected.isEmpty() ? detectError : detected, captured ? QStringLiteral("ok") : QString::fromUtf8(capture.readAllStandardError()).trimmed(),
                           readBack.isEmpty() ? QStringLiteral("not read back") : readBack));
        }
    }
    // PAL widescreen signalling reader (aspect auto-detection)
    {
        const Wss::Result wide = Wss::decode(Wss::synthesizeLine(QStringLiteral("1110"), 17.3));
        const Wss::Result full = Wss::decode(Wss::synthesizeLine(QStringLiteral("0001"), 24.0));
        const Wss::Result badParity = Wss::decode(Wss::synthesizeLine(QStringLiteral("1111"), 17.3));
        const Wss::Result flat = Wss::decode(QVector<float>(720, 16.f));
        check(QStringLiteral("WSS reader: 16:9 anamorphic, 4:3, bad parity and no WSS"),
              wide.aspect == Wss::Aspect::Wide && full.aspect == Wss::Aspect::FourThree
                  && badParity.aspect == Wss::Aspect::None && flat.aspect == Wss::Aspect::None,
              QStringLiteral("%1 / %2 / %3 / %4").arg(wide.group, full.group, badParity.group, flat.group));
    }
    // updater versions: flavour prefixes are not digits, semantic versions
    // beat the old date versions, and the release list yields the newest
    // published Qt6 release (not GTK, not a pre-release or draft)
    {
        const bool compareOk = UpdateManager::compareVersions(QStringLiteral("v1.0.0"), QStringLiteral("1.0.0")) == 0
                               && UpdateManager::compareVersions(QStringLiteral("v1.0.1"), QStringLiteral("1.0.0")) > 0
                               && UpdateManager::compareVersions(QStringLiteral("v1.10.0"), QStringLiteral("v1.9.9")) > 0
                               && UpdateManager::compareVersions(QStringLiteral("v1.0.0"), QStringLiteral("2026-11-25")) > 0
                               && UpdateManager::compareVersions(QStringLiteral("2026-11-25"), QStringLiteral("0.0.1")) < 0;
        // a GTK release (upstream date version, -gtk), a pre-release, a
        // draft and an old date-versioned release are all passed over
        const QByteArray list = R"([
            {"tag_name":"v2026.11.26-gtk","draft":false,"prerelease":false,"assets":[]},
            {"tag_name":"v1.3.0-rc1","draft":false,"prerelease":true,"assets":[]},
            {"tag_name":"v1.2.0","draft":true,"prerelease":false,"assets":[]},
            {"tag_name":"v1.1.0","draft":false,"prerelease":false,"html_url":"https://example.invalid/v1.1.0","assets":[
              {"name":"vrecord-qt6_1.1.0_windows_x86_64_setup.exe","browser_download_url":"https://example.invalid/setup.exe","size":1},
              {"name":"vrecord-qt6_1.1.0_macos_x86_64.app.zip","browser_download_url":"https://example.invalid/mac-x86_64.zip","size":1},
              {"name":"vrecord-qt6_1.1.0_macos_arm64.app.zip","browser_download_url":"https://example.invalid/mac-arm64.zip","size":1},
              {"name":"vrecord-qt6_1.1.0_linux_amd64.deb","browser_download_url":"https://example.invalid/amd64.deb","size":1},
              {"name":"vrecord-qt6_1.1.0_linux_arm64.deb","browser_download_url":"https://example.invalid/arm64.deb","size":1},
              {"name":"vrecord-qt6_1.1.0_linux_x86_64.AppImage","browser_download_url":"https://example.invalid/x86_64.AppImage","size":1},
              {"name":"vrecord-gtk_2026.11.26_linux_amd64.deb","browser_download_url":"https://example.invalid/gtk.deb","size":1},
              {"name":"SHA256SUMS.txt","browser_download_url":"https://example.invalid/sums","size":1}]},
            {"tag_name":"v2026.11.25","draft":false,"prerelease":false,"assets":[]},
            {"tag_name":"v1.0.0","draft":false,"prerelease":false,"assets":[]}
        ])";
        UpdateInfo picked;
        QString pickMessage;
        const bool parsed = UpdateManager::parseRelease(list, false, &picked, &pickMessage);
        check(QStringLiteral("Updater: Qt6 release picked from the list, semantic versions beat date versions"),
              // this platform's Qt6 package (Windows setup / macOS bundle /
              // Linux .deb), never the GTK .deb beside it
              compareOk && parsed && picked.tag == QStringLiteral("v1.1.0")
                  && picked.assetName.startsWith(QStringLiteral("vrecord-qt6_1.1.0_")),
              QStringLiteral("compare=%1 picked=%2 asset=%3 %4").arg(int(compareOk)).arg(picked.tag, picked.assetName, pickMessage));
#if defined(Q_OS_LINUX)
        // run from the AppImage: the AppImage, not the .deb
        UpdateInfo pickedPortable;
        QString portableMessage;
        const bool parsedPortable = UpdateManager::parseRelease(list, true, &pickedPortable, &portableMessage);
        const bool appImageExpected = QSysInfo::currentCpuArchitecture() != QStringLiteral("arm64");
        check(QStringLiteral("Updater: an AppImage updates to the AppImage"),
              appImageExpected ? (parsedPortable && pickedPortable.assetName.endsWith(QStringLiteral(".AppImage"))) : true,
              QStringLiteral("asset=%1 %2").arg(pickedPortable.assetName, portableMessage));
#endif
    }
    // audio constraints: Opus only in MKV / MP4, 2 capture channels drop the 3 & 4 mappings
    {
        setChoice(m_containerCombo, QStringLiteral("QuickTime"), QStringLiteral("QuickTime"));
        setChoice(m_audioCodecCombo, QStringLiteral("Opus"), QStringLiteral("Opus"));
        applyCodecConstraints();
        const bool opusRefused = choiceValue(m_audioCodecCombo) == QStringLiteral("24-bit PCM");
        setChoice(m_containerCombo, QStringLiteral("Matroska"), QStringLiteral("Matroska"));
        setChoice(m_audioCodecCombo, QStringLiteral("Opus"), QStringLiteral("Opus"));
        applyCodecConstraints();
        const bool opusKept = choiceValue(m_audioCodecCombo) == QStringLiteral("Opus") && !m_audioBitDepthCombo->isEnabled();
        setChoice(m_captureChannelsCombo, QStringLiteral("2"), QStringLiteral("2"));
        setChoice(m_audioMappingCombo, VrecordOptions::channelMappings().first(), VrecordOptions::channelMappings().first());
        applyCodecConstraints();
        const bool mappingLimited = !VrecordOptions::mappingNeedsFourChannels(m_audioMappingCombo->currentText());
        check(QStringLiteral("Audio options: Opus only in MKV / MP4, no bit depth for Opus, 2 channels limit the mapping"),
              opusRefused && opusKept && mappingLimited,
              QStringLiteral("refused=%1 kept=%2 mapping=%3").arg(opusRefused).arg(opusKept).arg(mappingLimited));
        // the other codecs ffmpeg cannot mux: FLAC in MOV / MXF, AAC in MXF,
        // Uncompressed / ProRes / HuffYUV in MP4, Uncompressed / HuffYUV in MXF
        bool codecsLimited = true;
        QStringList codecMisses;
        const struct { const char* container; const char* video; const char* audio; bool videoKept; bool audioKept; } cases[] = {
            {"QuickTime", "ProRes", "24-bit FLAC", true, false},
            {"MXF", "Uncompressed Video", "AAC", false, false},
            {"MXF", "ProRes (HQ)", "24-bit PCM", true, true},
            {"MP4", "HuffYUV", "24-bit FLAC", false, true},
            {"MP4", "JPEG2000", "AAC", true, true},
            {"Matroska", "HuffYUV", "24-bit FLAC", true, true},
        };
        for (const auto& c : cases) {
            setChoice(m_containerCombo, QString::fromLatin1(c.container), QString::fromLatin1(c.container));
            setChoice(m_videoCodecCombo, QString::fromLatin1(c.video), QString::fromLatin1(c.video));
            setChoice(m_audioCodecCombo, QString::fromLatin1(c.audio), QString::fromLatin1(c.audio));
            applyCodecConstraints();
            const bool videoOk = (m_videoCodecCombo->currentText() == QString::fromLatin1(c.video)) == c.videoKept
                                 && (c.videoKept || m_videoCodecCombo->currentText() == QStringLiteral("FFV1 version 3"));
            const bool audioOk = (choiceValue(m_audioCodecCombo) == QString::fromLatin1(c.audio)) == c.audioKept
                                 && (c.audioKept || choiceValue(m_audioCodecCombo) == QStringLiteral("24-bit PCM"));
            if (!videoOk || !audioOk) {
                codecsLimited = false;
                codecMisses << QStringLiteral("%1: %2 -> %3, %4 -> %5").arg(QString::fromLatin1(c.container), QString::fromLatin1(c.video),
                                                                            m_videoCodecCombo->currentText(), QString::fromLatin1(c.audio),
                                                                            choiceValue(m_audioCodecCombo));
            }
        }
        // the command line reaches every control: each has a setting or an
        // action name (and a control without one is caught)
        {
            const QStringList problems = cliParityProblems();
            auto* probeButton = new QPushButton(QStringLiteral("parity probe"), m_tabs->widget(0));
            probeButton->setVisible(true);
            const bool caught = cliParityProblems().size() > problems.size();
            delete probeButton;
            check(QStringLiteral("Command line parity: every GUI control has a CLI setting or action"), problems.isEmpty() && caught,
                  problems.isEmpty() ? (caught ? QString() : QStringLiteral("an unnamed control was not caught")) : problems.join(QStringLiteral("; ")));
        }
        {
            // the card's audio inputs in the shell's names, each with its ffmpeg name
            const QStringList embedded = DeckLinkDiscovery::audioInputNamesFromMask(1);
            const QStringList every = DeckLinkDiscovery::audioInputNamesFromMask(0x7f);
            QSet<QString> ffmpegNames;
            bool known = every.size() == 6;
            for (const QString& name : every) {
                known = known && VrecordOptions::audioInputs().contains(name);
                ffmpegNames.insert(VrecordOptions::ffmpegAudioInput(name));
            }
            check(QStringLiteral("Card inputs: audio inputs come from the card, in the backend's names"),
                  embedded == QStringList{QStringLiteral("SDI Embedded Audio")} && known && ffmpegNames.size() == 6,
                  QStringLiteral("embedded-only card: %1; all: %2").arg(embedded.join(QStringLiteral(", ")), every.join(QStringLiteral(", "))));
        }
        {
            // Standard: Auto follows the input and saves the standard it
            // followed; a standard picked by hand stays
            const int savedIndex = m_standardCombo->currentIndex();
            const QString savedAuto = m_autoStandard;
            m_standardCombo->setCurrentIndex(m_standardCombo->findText(QStringLiteral("Auto")));
            followInputMode(QStringLiteral("pal"));
            syncConfigFromUi();
            const bool followed = m_config.value(QStringLiteral("STANDARD_CHOICE")) == QStringLiteral("PAL")
                                  && m_config.value(QStringLiteral("STANDARD_ENFORCE_CHOICE")) == QStringLiteral("false");
            m_standardCombo->setCurrentIndex(m_standardCombo->findText(QStringLiteral("NTSC")));
            followInputMode(QStringLiteral("pal"));
            syncConfigFromUi();
            const bool held = m_config.value(QStringLiteral("STANDARD_CHOICE")) == QStringLiteral("NTSC")
                              && m_config.value(QStringLiteral("STANDARD_ENFORCE_CHOICE")) == QStringLiteral("true");
            m_autoStandard = savedAuto;
            m_enforcedInputNotice.clear();
            m_standardCombo->setCurrentIndex(savedIndex);
            updateStandardState();
            syncConfigFromUi();
            check(QStringLiteral("Standard: Auto follows the input, a standard picked by hand stays"), followed && held,
                  QStringLiteral("Auto followed PAL: %1; NTSC by hand kept: %2").arg(followed ? QStringLiteral("yes") : QStringLiteral("no"),
                                                                                    held ? QStringLiteral("yes") : QStringLiteral("no")));
        }
        {
            // Aspect: an HD input sets 16/9 and the SD aspect comes back when
            // the input is SD again (it used to stay 16/9, so every SD input,
            // test signal and playout after an HD input was shaped 16:9); an
            // SD output uses the SD aspect while the input is HD
            const int savedIndex = m_standardCombo->currentIndex();
            const QString savedAuto = m_autoStandard;
            const QString savedAspect = m_aspectRatioCombo->currentText();
            const bool savedEnforce = m_enforceAspectCheck->isChecked();
            const QVariant savedSd = QSettings().value(QStringLiteral("decklink/sdAspect"));
            const QString savedInput = currentRadioValue();
            const int savedUvcSize = m_uvcSizeCombo->currentIndex();
            m_enforceAspectCheck->setChecked(false);
            m_inputChoiceRadios.value(QStringLiteral("0"))->setChecked(true);
            m_standardCombo->setCurrentIndex(m_standardCombo->findText(QStringLiteral("Auto")));
            followInputMode(QStringLiteral("pal"));
            setChoice(m_aspectRatioCombo, QStringLiteral("4/3"), QStringLiteral("4/3"));
            updateDerivedState();
            followInputMode(QStringLiteral("Hi50"));
            const QString hdAspect = m_aspectRatioCombo->currentText();
            const QString outputAspect = outputConfig().value(QStringLiteral("ASPECT_RATIO_CHOICE"));
            // a UVC SD size after the HD DeckLink input: SD again (the shell
            // flags a 720x480 UVC recording with this aspect)
            if (m_uvcSizeCombo->findText(QStringLiteral("720x480")) < 0) {
                m_uvcSizeCombo->addItem(QStringLiteral("720x480"));
            }
            m_uvcSizeCombo->setCurrentIndex(m_uvcSizeCombo->findText(QStringLiteral("720x480")));
            m_inputChoiceRadios.value(QStringLiteral("3"))->setChecked(true);
            updateDerivedState();
            const QString uvcSdAspect = m_aspectRatioCombo->currentText();
            m_inputChoiceRadios.value(QStringLiteral("0"))->setChecked(true);
            updateDerivedState();
            const QString hdAgain = m_aspectRatioCombo->currentText();
            m_uvcSizeCombo->setCurrentIndex(savedUvcSize);
            followInputMode(QStringLiteral("pal"));
            const QString sdAspectBack = m_aspectRatioCombo->currentText();
            // a run that starts on an SD input with a 16/9 left by an HD
            // input of an earlier run: back to the SD aspect (4/3 here)
            setChoice(m_aspectRatioCombo, QStringLiteral("16/9"), QStringLiteral("16/9"));
            m_aspectEvaluated = false;
            updateDerivedState();
            const QString staleFixed = m_aspectRatioCombo->currentText();
            // 16/9 picked by hand for SD (an anamorphic tape) stays, also in
            // the next run
            setChoice(m_aspectRatioCombo, QStringLiteral("16/9"), QStringLiteral("16/9"));
            emit m_aspectRatioCombo->activated(m_aspectRatioCombo->currentIndex());
            m_aspectEvaluated = false;
            updateDerivedState();
            const QString pickedKept = m_aspectRatioCombo->currentText();
            if (QRadioButton* radio = m_inputChoiceRadios.value(savedInput)) {
                radio->setChecked(true);
            }
            // put everything back as it was
            if (savedSd.isValid()) {
                QSettings().setValue(QStringLiteral("decklink/sdAspect"), savedSd);
            } else {
                QSettings().remove(QStringLiteral("decklink/sdAspect"));
            }
            m_enforceAspectCheck->setChecked(savedEnforce);
            m_autoStandard = savedAuto;
            m_standardCombo->setCurrentIndex(savedIndex);
            setChoice(m_aspectRatioCombo, savedAspect, savedAspect);
            bool inputKnown = true;
            m_lastStandardHd = activeInputHd(&inputKnown);
            updateStandardState();
            syncConfigFromUi();
            check(QStringLiteral("Aspect: an HD input sets 16/9, SD outputs keep the SD aspect, an SD input (DeckLink or UVC) restores it"),
                  hdAspect == QStringLiteral("16/9") && outputAspect == QStringLiteral("4/3") && uvcSdAspect == QStringLiteral("4/3")
                      && hdAgain == QStringLiteral("16/9") && sdAspectBack == QStringLiteral("4/3") && staleFixed == QStringLiteral("4/3")
                      && pickedKept == QStringLiteral("16/9"),
                  QStringLiteral("PAL 4/3 -> 1080i50: %1 (SD output %2) -> UVC 720x480: %3 -> 1080i50: %4 -> PAL: %5; "
                                 "new run on SD with a stale 16/9: %6; 16/9 picked for SD, next run: %7")
                      .arg(hdAspect, outputAspect, uvcSdAspect, hdAgain, sdAspectBack, staleFixed, pickedKept));
        }
        {
            // a failed session is reported by its cause, not by the shell's closing lines
            const QString logPath = QDir(QDir::tempPath()).filePath(QStringLiteral("VrecordQt6-selftest-session.log"));
            QFile log(logPath);
            QString failure;
            if (log.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
                log.write("tput: No value for $TERM and no -T specified\n"
                          "Close the playback window to stop recording.\n"
                          "[in#0 @ 0x55a0a1faa2c0] Device does not support selected audio input.\n"
                          "[in#0 @ 0x55a0a1faa2c0] Could not set input configuration\n"
                          "Error opening input file DeckLink SDI 4K.\n"
                          " 2026-12-04T00:57:00 - vrecord exited a form in an unexpected way (P1_ERR=251), please report this error\n"
                          " 2026-12-04T00:57:00 - Error details: /usr/lib/vrecord/bin/ffmpeg-ma\n");
                log.close();
                failure = BackendController::sessionFailure(logPath);
                QFile::remove(logPath);
            }
            check(QStringLiteral("Session errors: the cause is shown, not the shell's closing lines"),
                  failure.startsWith(QStringLiteral("The capture card does not have the chosen Audio Input"))
                      && failure.contains(QStringLiteral("Device does not support selected audio input."))
                      && !failure.contains(QStringLiteral("tput")) && !failure.contains(QStringLiteral("Error details")),
                  failure);
        }
        {
            // DirectShow's two "I/O error" causes (seen 2026-12-09): a device
            // another program is using, and a device name that is not there
            // any more; Windows ffmpeg prints its context without "0x"
            const auto failureFor = [](const QByteArray& text) {
                const QString logPath = QDir(QDir::tempPath()).filePath(QStringLiteral("VrecordQt6-selftest-session.log"));
                QFile log(logPath);
                QString failure;
                if (log.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
                    log.write(text);
                    log.close();
                    failure = BackendController::sessionFailure(logPath);
                    QFile::remove(logPath);
                }
                return failure;
            };
            const QString busy = failureFor("[in#0 @ 000001f95c56b400] Could not run graph (sometimes caused by a device already in use by other application)\n"
                                            "[in#0 @ 000001f95c52f900] Error opening input: I/O error\n"
                                            "Error opening input file video=Some Capture:audio=Some Capture Audio.\n"
                                            "Error opening input files: I/O error\n");
            const QString missing = failureFor("[in#0 @ 000001c83bc6bf80] Could not find video device with name [GV-USB2 Composite] among source devices of type video.\n"
                                               "[in#0 @ 000001c83bc2d880] Error opening input: I/O error\n"
                                               "Error opening input files: I/O error\n");
            check(QStringLiteral("Session errors: a busy or missing DirectShow device is named, not only I/O error"),
                  busy.startsWith(QStringLiteral("The capture device would not start - another program"))
                      && busy.contains(QStringLiteral("\nCould not run graph"))
                      && missing.startsWith(QStringLiteral("The video device \"GV-USB2 Composite\" is not connected")),
                  busy + QStringLiteral(" | ") + missing);
        }
        {
            // scopes (tbc-analyse's maths on a decoded 4:2:2 picture): 75%
            // colour bars land on the vectorscope's 75% targets; the waveform
            // monitor reads 75% white at 75 IRE (PAL) and puts NTSC black at
            // 7.5 IRE; every scope draws an image of the size asked
            const Scopes::Frame bars = Scopes::colourBars(720, 576, 625, 0.75);
            static const int rgb[7][3] = {{1, 1, 1}, {1, 1, 0}, {0, 1, 1}, {0, 1, 0}, {1, 0, 1}, {1, 0, 0}, {0, 0, 1}};
            double worst = 0.0;
            for (int bar = 1; bar < 7; ++bar) {
                const int x = (2 * bar + 1) * 720 / 14;   // the bar's middle
                const QPointF point = Scopes::vectorscopePoint(bars.cbLine(0)[x / 2], bars.crLine(0)[x / 2], 625);
                const QPointF target = Scopes::vectorscopeTarget(0.75 * rgb[bar][0], 0.75 * rgb[bar][1], 0.75 * rgb[bar][2], 625);
                worst = std::max(worst, std::hypot(point.x() - target.x(), point.y() - target.y()));
            }
            const double white75 = Scopes::waveformIre(bars.yLine(0)[720 / 14], 625);
            const double ntscBlack = Scopes::waveformIre(64, 525);
            QStringList sizes;
            bool drawn = true;
            for (int i = 0; i < Scopes::kTypeCount; ++i) {
                Scopes::Settings settings;
                settings.type = Scopes::Type(i);
                settings.palette = palette();
                const QImage image = Scopes::render(bars, settings, QSize(640, 360));
                drawn = drawn && !image.isNull() && image.width() <= 640 && image.height() <= 360 && image.width() >= 300;
                sizes << QStringLiteral("%1 %2x%3").arg(Scopes::typeKey(settings.type)).arg(image.width()).arg(image.height());
            }
            check(QStringLiteral("Scopes: 75% bars on the vectorscope targets, waveform levels, every scope drawn"),
                  worst <= 3.0 && std::abs(white75 - 75.0) <= 0.5 && std::abs(ntscBlack - 7.5) <= 0.2 && drawn,
                  QStringLiteral("worst target miss %1 px of 1024; 75% white %2 IRE; NTSC black %3 IRE; %4")
                      .arg(worst, 0, 'f', 2).arg(white75, 0, 'f', 2).arg(ntscBlack, 0, 'f', 2).arg(sizes.join(QStringLiteral(", "))));

            // the picker's Video: the bars come out as 75% R'G'B' (191) at
            // the display aspect (4:3 PAL, 16:9 from the Aspect choice, HD
            // square pixels); Field 1 / Field 2 show the even / odd lines
            // only; the group window's four places start as four different views
            Scopes::Settings video;
            video.type = Scopes::Type::Video;
            const QImage picture = Scopes::render(bars, video, QSize(640, 360));
            int worstLevel = 0;
            for (int bar = 0; bar < 7 && !picture.isNull(); ++bar) {
                const QRgb pixel = picture.pixel((2 * bar + 1) * picture.width() / 14, picture.height() / 2);
                const int want[3] = {191 * rgb[bar][0], 191 * rgb[bar][1], 191 * rgb[bar][2]};
                worstLevel = std::max({worstLevel, std::abs(qRed(pixel) - want[0]), std::abs(qGreen(pixel) - want[1]),
                                       std::abs(qBlue(pixel) - want[2])});
            }
            Scopes::Frame wide = bars;
            wide.displayAspect = 16.0 / 9.0;
            const QSize wideSize = Scopes::render(wide, video, QSize(640, 480)).size();
            Scopes::Frame hd = Scopes::colourBars(960, 540, 0);
            const QSize hdSize = Scopes::render(hd, video, QSize(400, 400)).size();
            Scopes::Frame fields = bars;
            for (int line = 0; line < fields.height; ++line) {
                std::fill_n(fields.y.begin() + qsizetype(line) * fields.width, fields.width, uint16_t(line % 2 ? 940 : 64));
                std::fill_n(fields.cb.begin() + qsizetype(line) * (fields.width / 2), fields.width / 2, uint16_t(512));
                std::fill_n(fields.cr.begin() + qsizetype(line) * (fields.width / 2), fields.width / 2, uint16_t(512));
            }
            const auto fieldLevel = [&fields, &video](int field) {
                Scopes::Settings settings = video;
                settings.videoField = field;
                const QImage image = Scopes::render(fields, settings, QSize(320, 240));
                return image.isNull() ? -1 : qGray(image.pixel(image.width() / 2, image.height() / 2));
            };
            const int field1 = fieldLevel(1);
            const int field2 = fieldLevel(2);
            QSet<int> places;
            for (int place = 1; place <= 4; ++place) {
                places.insert(int(Scopes::groupDefaultType(place)));
            }
            check(QStringLiteral("Scopes: Video shows the picture (75% bars, display aspect, one field), four different views in the group window"),
                  picture.size() == QSize(480, 360) && worstLevel <= 3 && wideSize == QSize(640, 360) && hdSize == QSize(400, 225)
                      && field1 >= 0 && field1 <= 3 && field2 >= 252 && places.size() == 4 && places.contains(int(Scopes::Type::Video)),
                  QStringLiteral("4:3 %1x%2, worst bar level miss %3 of 255; 16:9 %4x%5; HD %6x%7; field 1 grey %8, field 2 grey %9; group places %10")
                      .arg(picture.width()).arg(picture.height()).arg(worstLevel).arg(wideSize.width()).arg(wideSize.height())
                      .arg(hdSize.width()).arg(hdSize.height()).arg(field1).arg(field2).arg(places.size()));
        }
        {
            // the counters: the bundled face at one pixel size on every
            // platform, and a box measured from the digits
            const QFont face = m_timecodeEdit->font();
            const QFontInfo drawn(face);
            const bool bundled = QFileInfo(QStringLiteral(":/fonts/DejaVuSansMono.ttf")).size() > 300000
                                 && drawn.family() == QStringLiteral("DejaVu Sans Mono") && face.pixelSize() == 15
                                 && m_positionLabel->font() == face && m_deckTimecodeLabel->font() == face;
            const int parts = 2 * m_counterPanel->frameWidth() + m_counterPanel->layout()->contentsMargins().left()
                              + m_counterPanel->layout()->contentsMargins().right() + m_timecodeEdit->width() + m_positionLabel->width();
            check(QStringLiteral("Counter: one bundled face and a box measured from the digits"),
                  bundled && m_counterPanel->width() == parts && m_timecodeEdit->height() == m_positionLabel->height(),
                  QStringLiteral("%1 %2 px, box %3 px for parts %4 px").arg(drawn.family()).arg(face.pixelSize()).arg(m_counterPanel->width()).arg(parts));
        }
        check(QStringLiteral("Codec options: only what the container can hold (FLAC / AAC / Uncompressed / ProRes / HuffYUV)"),
              codecsLimited, codecMisses.join(QStringLiteral("; ")));
        setChoice(m_containerCombo, QStringLiteral("Matroska"), QStringLiteral("Matroska"));
        setChoice(m_videoCodecCombo, QStringLiteral("FFV1 version 3"), QStringLiteral("FFV1 version 3"));
        setChoice(m_audioCodecCombo, QStringLiteral("Opus"), QStringLiteral("Opus"));
        applyCodecConstraints();
        // the 16-bit / 4-channel settings must still pass the shell's option review below
        setChoice(m_audioBitDepthCombo, QStringLiteral("16-bit"), QStringLiteral("16-bit"));
        setChoice(m_captureChannelsCombo, QStringLiteral("4"), QStringLiteral("4"));
        updateDerivedState();
    }

    saveConfig();
    check(QStringLiteral("Save Settings writes the config file"), QFileInfo::exists(m_config.configPath), m_config.configPath);

    // the shell's _review_option aborts `vrecord -r` (exit 2, before ffmpeg
    // or ffplay start) on any value outside its option arrays
    {
        const VrecordConfig saved = VrecordConfig::load(QStringLiteral("vrecord"), m_config.configPath);
        const QList<QPair<QString, QStringList>> shellLists{
            {QStringLiteral("VIDEO_INPUT_CHOICE"), VrecordOptions::videoInputs()},
            {QStringLiteral("AUDIO_INPUT_CHOICE"), VrecordOptions::audioInputs()},
            {QStringLiteral("VIDEO_BIT_DEPTH_CHOICE"), VrecordOptions::bitDepths()},
            {QStringLiteral("AUDIO_MAPPING_CHOICE"), VrecordOptions::channelMappings()},
            {QStringLiteral("STANDARD_CHOICE"), VrecordOptions::standards()},
            {QStringLiteral("ASPECT_RATIO_CHOICE"), VrecordOptions::aspectRatios()},
            {QStringLiteral("NTSC_43_SAR_CHOICE"), VrecordOptions::ntsc43Sars()},
            {QStringLiteral("NTSC_169_SAR_CHOICE"), VrecordOptions::ntsc169Sars()},
            {QStringLiteral("PAL_43_SAR_CHOICE"), VrecordOptions::pal43Sars()},
            {QStringLiteral("PAL_169_SAR_CHOICE"), VrecordOptions::pal169Sars()},
            {QStringLiteral("WAVEFORM_SCALE_CHOICE"), VrecordOptions::waveformScales()},
            {QStringLiteral("SIGNAL_VIEW_CHOICE"), VrecordOptions::signalViews()},
            {QStringLiteral("SIGNAL_INT_CHOICE"), VrecordOptions::signalInterlacements()},
            {QStringLiteral("MONITOR_AUDIO_CHOICE"), VrecordOptions::monitorAudio()},
            {QStringLiteral("PLAYBACKVIEW_CHOICE"), VrecordOptions::playbackViews()},
            {QStringLiteral("CONTAINER_CHOICE"), VrecordOptions::containers()},
            {QStringLiteral("VIDEO_CODEC_CHOICE"), VrecordOptions::videoCodecs()},
            {QStringLiteral("FFV1_SLICES_CHOICE"), VrecordOptions::ffv1Slices()},
            {QStringLiteral("AUDIO_CODEC_CHOICE"), VrecordOptions::audioCodecs()},
            {QStringLiteral("AUDIO_BIT_DEPTH_CHOICE"), VrecordOptions::audioBitDepths()},
            {QStringLiteral("EMBED_LOGS_CHOICE"), VrecordOptions::embedLogs()},
            {QStringLiteral("AJA_VIDEO_INPUT_CHOICE"), VrecordOptions::ajaVideoInputs()},
            {QStringLiteral("AJA_AUDIO_INPUT_CHOICE"), VrecordOptions::ajaAudioInputs()},
            {QStringLiteral("AJA_NTSC_SETUP_CHOICE"), VrecordOptions::ajaNtscSetups()},
            {QStringLiteral("AJA_COMPONENT_LEVELS_CHOICE"), VrecordOptions::ajaComponentLevels()},
        };
        QStringList rejected;
        for (const auto& entry : shellLists) {
            const QString value = saved.value(entry.first);
            if (!entry.second.contains(value)) {
                rejected << QStringLiteral("%1=\"%2\"").arg(entry.first, value);
            }
        }
        const bool hdOk = !VrecordOptions::isHdStandard(saved.value(QStringLiteral("STANDARD_CHOICE")))
            || saved.value(QStringLiteral("HD_CHOICE")) == QStringLiteral("true");
        if (!hdOk) {
            rejected << QStringLiteral("HD_CHOICE not true for an HD standard");
        }
        check(QStringLiteral("Saved settings pass the shell backend's option review"), rejected.isEmpty(), rejected.join(QStringLiteral(", ")));
    }

    m_idEdit->setText(QStringLiteral("selftest"));
    // DeckLink input: the user's saved UVC mode with no UVC device present
    // would (rightly) refuse to record
    setRadioValue(QStringLiteral("0"));
    BackendController::clearCaptured();
    startRecord();
    check(QStringLiteral("Record action runs the backend with -r"),
          BackendController::capturedAnyContaining(QStringLiteral(" -r ")));

    BackendController::clearCaptured();
    startPassthrough();
    check(QStringLiteral("Passthrough action runs the backend with -p"),
          BackendController::capturedAnyContaining(QStringLiteral(" -p ")));

    BackendController::clearCaptured();
    startAudioCheck();
    check(QStringLiteral("Audio Check action runs the backend with -a"),
          BackendController::capturedAnyContaining(QStringLiteral(" -a ")));

    // the temp folder: the package root is read-only in a mounted AppImage
    const QString tempPlayFile = QDir::temp().filePath(QStringLiteral("selftest-play.mkv"));
    {
        QFile placeholder(tempPlayFile);
        placeholder.open(QIODevice::WriteOnly | QIODevice::Truncate);
    }
    m_playFileEdit->setText(QDir::toNativeSeparators(tempPlayFile));
    BackendController::clearCaptured();
    startFileOutput();
    const QString filePlayCapture = BackendController::capturedCommands().join(QLatin1Char(' '));
    check(QStringLiteral("Play File to Output streams the file to the decklink output"),
          filePlayCapture.contains(QStringLiteral("-stream_loop"))
              && filePlayCapture.contains(QStringLiteral("selftest-play.mkv"))
              && filePlayCapture.contains(QStringLiteral("decklink")));
    QFile::remove(tempPlayFile);

    BackendController::clearCaptured();
    m_backend.stepFileOutput(100, nullptr);
    check(QStringLiteral("Player step control seeks the playout"),
          BackendController::capturedAnyContaining(QStringLiteral(" -ss ")));

    // every offered connector must exist on the selected hardware
    bool unsupportedOffered = false;
    const QString selfTestDevice = m_deckLinkCombo->currentData().toString();
    for (const auto& device : m_devices) {
        if (device.modelName != selfTestDevice) {
            continue;
        }
        const QStringList supported = DeckLinkDiscovery::connectionNamesFromMask(device.videoOutputConnections);
        for (int i = 1; i < m_videoOutputConnectionCombo->count(); ++i) {
            if (!supported.contains(m_videoOutputConnectionCombo->itemText(i))) {
                unsupportedOffered = true;
            }
        }
        break;
    }
    check(QStringLiteral("Output connector list matches the device hardware"), !unsupportedOffered);

    m_backend.togglePauseFileOutput();
    check(QStringLiteral("Pause toggle holds the playout"), m_backend.isFileOutputPaused());
    m_backend.togglePauseFileOutput();
    check(QStringLiteral("Resume returns the playout to playing"),
          m_backend.isFileOutputActive() && !m_backend.isFileOutputPaused());

    BackendController::clearCaptured();
    stopAllOutputs();
    check(QStringLiteral("Stop Output stops tracked outputs"),
          BackendController::capturedAnyContaining(QStringLiteral("taskkill")) && !m_testSignalOutputCheck->isChecked());

    m_testSignalOutputCheck->click();
    const QString signalStartCapture = BackendController::capturedCommands().join(QLatin1Char(' '));
    check(QStringLiteral("Test signal checkbox starts the generator on the selected device"),
          m_testSignalOutputCheck->isChecked()
              && signalStartCapture.contains(QStringLiteral("decklink"))
              && signalStartCapture.contains(m_videoOutputDeviceCombo->currentData().toString()),
          signalStartCapture);

    BackendController::clearCaptured();
    m_testSignalOutputCheck->click();
    check(QStringLiteral("Test signal checkbox stop kills the tracked process"),
          !m_testSignalOutputCheck->isChecked() && BackendController::capturedAnyContaining(QStringLiteral("taskkill")));

    const QString originalConnection = originalConfig.value(QStringLiteral("VIDEO_OUTPUT_CONNECTION_CHOICE"), QStringLiteral("Auto"));
    if (originalConnection.isEmpty() || originalConnection == QStringLiteral("Auto")) {
        results << QStringLiteral("SKIP: Video Output connector SDK apply (set to Auto; select a connector to enable this check)");
    } else {
        m_videoOutputConnectionCombo->setCurrentText(originalConnection);
        applyVideoOutputConnection();
        check(QStringLiteral("Video Output connector applies through the SDK"),
              statusBar()->currentMessage().contains(QStringLiteral("SDK verified")),
              statusBar()->currentMessage());
    }

    m_themeCombo->setCurrentText(QStringLiteral("Light"));
    m_themeCombo->setCurrentText(QStringLiteral("Dark"));
    QPalette darkPalette;
    darkPalette.setColor(QPalette::Window, QColor(53, 53, 53));
    check(QStringLiteral("Theme selection applies the dark palette"),
          QApplication::palette().color(QPalette::Window) == darkPalette.color(QPalette::Window));

    {
        // drag and drop: real QDragEnter/QDrop events through the filters
        // a file that surely exists (this program) and its folder
        const QString file = QCoreApplication::applicationFilePath();
        const QString folder = QFileInfo(file).absolutePath();
        const auto dropOnto = [](QWidget* widget, const QString& path) {
            QMimeData mime;
            mime.setUrls({QUrl::fromLocalFile(path)});
            const QPoint pos = widget->rect().center();
            QDragEnterEvent enter(pos, Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
            QCoreApplication::sendEvent(widget, &enter);
            if (!enter.isAccepted() || enter.dropAction() == Qt::IgnoreAction) {
                return false;
            }
            QDropEvent drop(QPointF(pos), Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
            QCoreApplication::sendEvent(widget, &drop);
            return drop.isAccepted() && drop.dropAction() != Qt::IgnoreAction;
        };
        const QString savedDir = m_dirEdit->text();
        const QString savedLogDir = m_logDirEdit->text();
        const QString savedPlay = m_playFileEdit->text();
        const auto same = [](const QString& a, const QString& b) {
            return QDir::cleanPath(QDir::fromNativeSeparators(a)).compare(QDir::cleanPath(QDir::fromNativeSeparators(b)), Qt::CaseInsensitive) == 0;
        };
        m_dirEdit->clear();
        const bool dirOk = dropOnto(m_dirEdit, folder) && same(m_dirEdit->text(), folder);
        m_dirEdit->clear();
        const bool dirFromFileOk = dropOnto(m_dirEdit, file) && same(m_dirEdit->text(), folder);
        m_logDirEdit->clear();
        const bool logDirOk = dropOnto(m_logDirEdit, folder) && same(m_logDirEdit->text(), folder);
        m_playFileEdit->clear();
        const bool playOk = dropOnto(m_playFileEdit, file) && same(m_playFileEdit->text(), file);
        m_playFileEdit->clear();
        const bool viewOk = dropOnto(m_outputView, file) && same(m_playFileEdit->text(), file);
        const bool folderRefused = !dropOnto(m_playFileEdit, folder);
        m_dirEdit->clear();
        m_playFileEdit->clear();
        const bool windowOk = dropOnto(centralWidget(), folder) && same(m_dirEdit->text(), folder)
                              && dropOnto(centralWidget(), file) && same(m_playFileEdit->text(), file);
        m_dirEdit->setText(savedDir);
        m_logDirEdit->setText(savedLogDir);
        m_playFileEdit->setText(savedPlay);
        check(QStringLiteral("Drag and drop sets folder and file paths"),
              dirOk && dirFromFileOk && logDirOk && playOk && viewOk && folderRefused && windowOk,
              QStringLiteral("dir=%1 dirFromFile=%2 logDir=%3 play=%4 outputView=%5 folderRefused=%6 window=%7")
                  .arg(dirOk).arg(dirFromFileOk).arg(logDirOk).arg(playOk).arg(viewOk).arg(folderRefused).arg(windowOk));
    }

    // MISRC GUI stop link: against a stand-in hub on a free loopback port,
    // the link says hello, reports MISRC GUI's stop with its reason, follows
    // only the reasons ticked, and sends vrecord's own stop in the protocol
    {
        QTcpServer hub;
        const bool listening = hub.listen(QHostAddress::LocalHost, 0);
        MisrcStopLink link;
        link.setPort(hub.serverPort());
        QString gotApp, gotReason;
        connect(&link, &MisrcStopLink::stopReceived, &link, [&](const QString& a, const QString& r) {
            gotApp = a;
            gotReason = r;
        });
        link.setEnabled(true);
        QTcpSocket* peer = nullptr;
        cliWait(5, [&] {
            if (!peer && hub.hasPendingConnections()) {
                peer = hub.nextPendingConnection();
            }
            return peer != nullptr;
        });
        QByteArray fromLink;
        if (peer) {
            peer->write("hello app=misrc-gui proto=1\n");
            peer->flush();
            cliWait(5, [&] {
                fromLink += peer->readAll();
                return link.isLinked() && fromLink.contains('\n');
            });
            peer->write("stop app=misrc-gui reason=level\r\n");
            peer->flush();
            cliWait(5, [&] { return !gotReason.isEmpty(); });
            link.announceStop(QStringLiteral("external"));
            cliWait(5, [&] {
                fromLink += peer->readAll();
                return fromLink.contains("reason=external\n");
            });
        }
        check(QStringLiteral("MISRC GUI stop link: hello, a stop with its reason, vrecord's stop sent"),
              listening && peer && link.isLinked() && link.peerName() == QStringLiteral("misrc-gui")
                  && fromLink.startsWith("hello app=vrecord-qt6 proto=1\n") && gotApp == QStringLiteral("misrc-gui")
                  && gotReason == QStringLiteral("level") && fromLink.contains("stop app=vrecord-qt6 reason=external\n"),
              QStringLiteral("linked=%1 peer=%2 got=%3/%4 sent=%5")
                  .arg(link.isLinked()).arg(link.peerName(), gotApp, gotReason, QString::fromUtf8(fromLink).trimmed()));
        // the reasons vrecord follows come from the check boxes
        const bool wasLinked = m_misrcLinkCheck->isChecked();
        m_misrcLinkCheck->setChecked(true);
        m_misrcStopChecks.value(QStringLiteral("level"))->setChecked(true);
        m_misrcStopChecks.value(QStringLiteral("manual"))->setChecked(false);
        m_misrcStopChecks.value(QStringLiteral("other"))->setChecked(false);
        const bool followLevel = followsMisrcReason(QStringLiteral("level"));
        const bool followManual = followsMisrcReason(QStringLiteral("manual"));
        const bool followExit = followsMisrcReason(QStringLiteral("exit"));   // grouped as other
        m_misrcStopChecks.value(QStringLiteral("other"))->setChecked(true);
        const bool followExitOther = followsMisrcReason(QStringLiteral("exit"));
        m_misrcLinkCheck->setChecked(false);
        const bool followUnlinked = followsMisrcReason(QStringLiteral("level"));
        m_misrcLinkCheck->setChecked(wasLinked);
        check(QStringLiteral("MISRC GUI stop link: only the ticked reasons stop the recording"),
              followLevel && !followManual && !followExit && followExitOther && !followUnlinked,
              QStringLiteral("level=%1 manual=%2 exit=%3 exit+other=%4 unlinked=%5")
                  .arg(followLevel).arg(followManual).arg(followExit).arg(followExitOther).arg(followUnlinked));
    }

    updateDerivedState();
    check(QStringLiteral("Summary and validation panels populate"),
          !m_summaryText->toPlainText().isEmpty() && !m_validationText->toPlainText().isEmpty());

    m_config = originalConfig;
    populateFromConfig();
    syncConfigFromUi();
    QStringList changed;
    for (auto it = originalConfig.values.constBegin(); it != originalConfig.values.constEnd(); ++it) {
        if (m_config.value(it.key()) != it.value()) {
            changed << QStringLiteral("%1: '%2' -> '%3'").arg(it.key(), it.value(), m_config.value(it.key()));
        }
    }
    check(QStringLiteral("User settings are restored intact after the test"), changed.isEmpty(), changed.join(QStringLiteral("; ")));
    QFile::remove(QDir(Platform::stateDir(m_backend.packageRoot())).filePath(QStringLiteral("VrecordQt6-selftest.conf")));

    BackendController::setTestMode(false);
    BackendController::clearCaptured();

    int failures = 0;
    for (const QString& line : results) {
        if (line.startsWith(QStringLiteral("FAIL"))) {
            ++failures;
        }
    }
    results.prepend(QStringLiteral("SELF TEST: %1 checks, %2 failures").arg(results.size()).arg(failures));
    return results;
}

void MainWindow::setComboValue(QComboBox* combo, const QString& value) {
    const int byText = combo->findText(value);
    if (byText >= 0) {
        combo->setCurrentIndex(byText);
        return;
    }
    const int byData = combo->findData(value);
    if (byData >= 0) {
        combo->setCurrentIndex(byData);
        return;
    }
    if (!value.isEmpty()) {
        combo->addItem(value, value);
        combo->setCurrentIndex(combo->count() - 1);
    }
}

void MainWindow::setChoice(QComboBox* combo, const QString& value, const QString& fallback) {
    // shell option combos never grow: an unknown value falls back to the
    // default instead of being written back to the config
    int index = combo->findData(value);
    if (index < 0) {
        index = combo->findText(value);
    }
    if (index < 0) {
        index = combo->findData(fallback);
    }
    if (index < 0) {
        index = combo->findText(fallback);
    }
    combo->setCurrentIndex(qMax(index, 0));
}

void MainWindow::setRadioValue(const QString& value) {
    if (m_inputChoiceRadios.contains(value)) {
        m_inputChoiceRadios[value]->setChecked(true);
    } else if (!m_inputChoiceRadios.isEmpty()) {
        m_inputChoiceRadios.first()->setChecked(true);
    }
}

QString MainWindow::currentRadioValue() const {
    for (auto it = m_inputChoiceRadios.constBegin(); it != m_inputChoiceRadios.constEnd(); ++it) {
        if (it.value()->isChecked()) {
            return it.key();
        }
    }
    return QStringLiteral("0");
}
void MainWindow::applySelectedTheme() {
    if (QApplication* app = qobject_cast<QApplication*>(QApplication::instance())) {
        // Fusion, wrapped once so tab labels keep their descenders
        if (app->style()->objectName() != QStringLiteral("vrecord-tab-padding")
            && QStyleFactory::keys().contains(QStringLiteral("Fusion"), Qt::CaseInsensitive)) {
            if (QStyle* fusion = QStyleFactory::create(QStringLiteral("Fusion"))) {
                app->setStyle(new TabPaddingStyle(fusion));
            }
        }

        const QString choice = m_themeCombo ? m_themeCombo->currentText() : QStringLiteral("Dark");
        if (choice == QStringLiteral("Light")) {
            app->setPalette(stockLightPalette());
        } else if (choice == QStringLiteral("System")) {
            app->setPalette(systemPrefersDarkTheme() ? stockDarkPalette() : stockLightPalette());
        } else {
            app->setPalette(stockDarkPalette());
        }
        updateBarLabel();   // its own text colour follows the new palette

        app->setStyleSheet(QStringLiteral(
            "QLineEdit, QTextEdit, QPlainTextEdit {"
            " color: palette(text);"
            " selection-color: palette(highlighted-text);"
            " selection-background-color: palette(highlight);"
            "}"));
    }
}

void MainWindow::updateDerivedState() {
    // while populateFromConfig() fills the widgets one by one, every
    // textChanged lands here: syncing then would copy the not-yet-filled
    // widgets (stale values) back over the config being loaded
    if (m_populating) {
        return;
    }
    applyMisrcLink();
    applyCodecConstraints();
    autoAspectForStandard();
    updateDeckVbiState();
    syncConfigFromUi();
    // the scopes' Video shows an SD picture at the Aspect choice, as the input preview does
    m_scopeHub->setDisplayAspect(sdAspect().startsWith(QStringLiteral("16/9")) ? 16.0 / 9.0 : 4.0 / 3.0);
    const bool ffplayMonitor = m_ffplayMonitorCheck->isChecked();
    m_playbackViewCombo->setEnabled(ffplayMonitor);
    m_playbackPassCombo->setEnabled(ffplayMonitor);
    m_ffplayAspectCombo->setEnabled(ffplayMonitor);
    // relay copies the input to the output, so it overrides the output standard
    const bool relayOn = m_previewRelayCheck->isChecked();
    m_outputStandardCombo->setEnabled(!relayOn);
    m_outputScalingCombo->setEnabled(!relayOn);
    m_outputRateCombo->setEnabled(!relayOn);
    m_gpuDecodeCheck->setEnabled(!relayOn);
    m_outputStandardCombo->setToolTip(relayOn ? QStringLiteral("Relay is on: the output follows the input mode.")
                                              : QStringLiteral("Standard sent to the hardware output for file playout and the test signal.\n"
                                                               "Auto plays files in their native mode; independent of the capture Standard."));
    // every change is kept: save shortly after the last edit
    if (!BackendController::testMode() && m_autosaveTimer) {
        m_autosaveTimer->start();
    }
    m_summaryText->setPlainText(m_config.summary());
    const QStringList issues = m_config.validate();
    QString validationText = issues.isEmpty() ? QStringLiteral("OK") : issues.join(QLatin1Char('\n'));
    if (!m_selfTestResults.isEmpty()) {
        validationText += QStringLiteral("\n--- Auto load self test ---\n") + m_selfTestResults.join(QLatin1Char('\n'));
    }
    m_validationText->setPlainText(validationText);
    // the FFmpeg Status box is filled by the component check (refreshComponents)
    QString envText;
    QTextStream envStream(&envText);
    envStream << "Config file: " << QDir::toNativeSeparators(m_config.configPath) << '\n';
    envStream << "Theme: " << m_themeCombo->currentText() << '\n';
    envStream << "Input mode: " << currentRadioValue() << '\n';
    m_environmentText->setPlainText(envText);
    m_previewInfoText->setPlainText(QStringLiteral("Hardware output: %1\nRelay device: %2\nPlay file: %3\nRelay enabled: %4\nAuto-detect format: %5")
                                        .arg(m_videoOutputDeviceCombo->currentText().isEmpty() ? QStringLiteral("(none)") : m_videoOutputDeviceCombo->currentText(),
                                             m_relayDeviceCombo->currentText().isEmpty() ? QStringLiteral("(none)") : m_relayDeviceCombo->currentText(),
                                             m_playFileEdit->text().trimmed().isEmpty() ? QStringLiteral("(none)") : m_playFileEdit->text().trimmed(),
                                             m_previewRelayCheck->isChecked() ? QStringLiteral("yes") : QStringLiteral("no"),
                                             m_outputStandardCombo->currentIndex() == 0 ? QStringLiteral("yes") : QStringLiteral("no")));
    m_outputInfoText->setPlainText(QStringLiteral("Test signal: %1\nOutput device: %2\nStandard: %3\nPattern: %4\nAudio: %5\nConnector: %6")
                                       .arg(m_testSignalOutputCheck->isChecked() ? QStringLiteral("enabled") : QStringLiteral("disabled"),
                                            m_videoOutputDeviceCombo->currentText().isEmpty() ? QStringLiteral("(none)") : m_videoOutputDeviceCombo->currentText(),
                                            inputStandard().isEmpty() ? QStringLiteral("(none)") : inputStandard(),
                                            m_testPatternCombo->currentText(),
                                            m_testAudioCombo->currentText(),
                                            m_videoOutputConnectionCombo->currentText()));
}

void MainWindow::showError(const QString& message) {
    // the command line: printed and kept for the step's result, never modal
    if (s_cliMode) {
        m_cliErrors << message;
        appendActivity(QStringLiteral("error: %1").arg(QString(message).replace(QLatin1Char('\n'), QLatin1Char(' '))));
        fprintf(stderr, "error: %s\n", qPrintable(message));
        fflush(stderr);
        return;
    }
    // the self-test runs unattended (CI: offscreen, no card): a modal box
    // there would wait forever for a click, so log the message instead
    if (BackendController::testMode()) {
        appendActivity(QStringLiteral("error (self-test, not shown): %1").arg(QString(message).replace(QLatin1Char('\n'), QLatin1Char(' '))));
        fprintf(stderr, "self-test error dialog suppressed: %s\n", qPrintable(message));
        fflush(stderr);
        return;
    }
    QMessageBox::warning(this, QStringLiteral("Vrecord"), message);
}

// ---------------------------------------------------------------- MISRC GUI stop link

void MainWindow::applyMisrcLink() {
    if (!m_misrcLink || !m_misrcLinkCheck) {
        return;
    }
    m_misrcLink->setEnabled(m_misrcLinkCheck->isChecked());
    if (m_misrcLinkStatus) {
        m_misrcLinkStatus->setText(m_misrcLink->statusText());
    }
}

bool MainWindow::followsMisrcReason(const QString& reason) const {
    if (!m_misrcLinkCheck || !m_misrcLinkCheck->isChecked()) {
        return false;
    }
    const QCheckBox* check = m_misrcStopChecks.value(MisrcStopLink::reasonGroup(reason));
    return check && check->isChecked();
}

void MainWindow::onMisrcStop(const QString& app, const QString& reason) {
    const bool recording = m_backend.isShellRunning() && m_backend.shellMode() == QStringLiteral("record");
    if (!recording) {
        appendActivity(QStringLiteral("MISRC GUI link: %1 stopped (%2) - vrecord is not recording").arg(app, reason));
        return;
    }
    if (!followsMisrcReason(reason)) {
        appendActivity(QStringLiteral("MISRC GUI link: %1 stopped (%2) - not followed (Config > MISRC GUI)").arg(app, reason));
        return;
    }
    appendActivity(QStringLiteral("MISRC GUI link: %1 stopped (%2) - stopping the recording").arg(app, reason));
    statusBar()->showMessage(QStringLiteral("Recording stopped with %1 (%2)").arg(app, reason), 8000);
    if (m_recordStopReason.isEmpty()) {
        m_recordStopReason = QStringLiteral("external");
    }
    m_backend.stopShell();
}

QString MainWindow::recordFinishReason(int exitCode) const {
    if (!m_recordStopReason.isEmpty()) {
        return m_recordStopReason;
    }
    if (exitCode != 0) {
        return QStringLiteral("error");
    }
    // ended by itself: the recording time ran out, or the player window was
    // closed (the command line has no player window: it ends on its time,
    // and the test signal records faster than real time)
    const qint64 limit = static_cast<qint64>(m_durationHoursEdit->text().toDouble() * 3600 + m_durationMinutesEdit->text().toDouble() * 60
                                             + m_durationSecondsEdit->text().toDouble());
    const qint64 elapsed = (QDateTime::currentMSecsSinceEpoch() - m_recordStartedMs) / 1000;
    if (limit > 0 && (elapsed + 2 >= limit || s_cliMode)) {
        return QStringLiteral("timer");
    }
    return QStringLiteral("manual");
}

void MainWindow::announceRecordStop(const QString& reason, int flushMs) {
    if (m_recordStopAnnounced) {
        return;
    }
    m_recordStopAnnounced = true;
    if (m_misrcLink && m_misrcLink->announceStop(reason, flushMs)) {
        appendActivity(QStringLiteral("MISRC GUI link: sent stop (%1)").arg(reason));
    }
}
