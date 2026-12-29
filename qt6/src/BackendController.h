#pragma once

#include <array>
#include <memory>

#include "DeckLinkDiscovery.h"

#include "AjaCards.h"
#include "FrameFeed.h"
#include "UvcCapture.h"
#include "VideoModes.h"
#include "VrecordConfig.h"
#include "scopes/ScopeTypes.h"

#include <QHash>
#include <QImage>
#include <QObject>
#include <QPointer>
#include <QProcess>
#include <QProcessEnvironment>
#include <QSize>
#include <QVector>
#include <QString>

class QTimer;

class BackendController : public QObject {
    Q_OBJECT
public:
    explicit BackendController(const QString& packageRoot, QObject* parent = nullptr);
    ~BackendController() override;

    QString packageRoot() const;
    QString ffmpegExecutable() const { return ffmpegPath(); }
    QString ffprobeExecutable() const { return ffprobePath(); }
    bool saveConfig(const VrecordConfig& config, QString* errorMessage = nullptr) const;

    // GUI mode: outputs run as managed processes that also feed the output
    // pane. CLI tools (vsignal, the wiring test) leave the test signal
    // detached so it outlives the tool, tracked through a PID file.
    void setManagedOutputs(bool managed) { m_managedOutputs = managed; }

    static void setTestMode(bool enabled);
    // extra vrecord options for every Record / Passthrough / Audio Check
    // session (the command line's --test-signal passes -s: the shell's
    // built-in test signal instead of a capture device)
    static void setSessionArguments(const QStringList& arguments);
    // sessions record the test signal (-s among the session arguments)
    static bool sessionTestSignal();
    // the session log's file name: test and scratch runs keep their own, so
    // they never overwrite the log of the user's last session
    static void setSessionLogName(const QString& name);
    // why a session failed, read from its log: a plain reason where the
    // failure is a known one, then the tools' own error lines
    static QString sessionFailure(const QString& logPath);
    // a session that ran but says its input signal was missing: that line
    static QString sessionSignalWarning(const QString& logPath);
    static bool testMode();
    static QStringList capturedCommands();
    static void clearCaptured();
    static bool capturedAnyContaining(const QString& needle);

    // shell backend sessions (vrecord -r / -p / -a): the card is released
    // first, the session runs with the same environment Vrecord.exe gives the
    // GTK frontend, and shellFinished reports the outcome
    bool startRecord(const VrecordConfig& config, QString* errorMessage = nullptr);
    bool startPassthrough(const VrecordConfig& config, QString* errorMessage = nullptr);
    bool startAudioCheck(const VrecordConfig& config, QString* errorMessage = nullptr);
    bool stopShell();
    bool isShellRunning() const;
    // the session's monitor shows in the input pane (ffplay window off)
    bool isSessionMonitorActive() const;
    QString shellMode() const { return m_shellMode; }
    QString shellLogPath() const;

    // hardware output
    bool startFileOutput(const VrecordConfig& config, QString* errorMessage = nullptr);
    // a running playout picks up new conversion settings at the frame it is on
    bool restartFileOutput(const VrecordConfig& config, QString* errorMessage = nullptr);
    bool stopAllOutputs(const VrecordConfig& config, QString* errorMessage = nullptr);
    bool setTestSignalOutput(const VrecordConfig& config, bool enabled, QString* errorMessage = nullptr);
    // cheap (no PID-file / tasklist check): safe to call per frame
    bool isManagedTestSignalRunning() const { return m_testSignalFeed && m_testSignalFeed->isRunning(); }
    // running, or still in its settle / launch steps
    bool isManagedTestSignalActive() const { return m_testSignalStarting || isManagedTestSignalRunning(); }
    // UVC Auto size: the raster the device opened at, this run or an earlier
    // one (invalid: not seen yet)
    QSize uvcAutoRaster(const QString& device) const;
    // mode (the output mode about to play): with the connector on Auto, the
    // connectors that can carry it are switched on (SD: analog Composite /
    // S-Video too); *note says which, or that a chosen connector cannot
    // carry the mode. Without a mode, Auto leaves the card as it is.
    bool applyVideoOutputConnection(const VrecordConfig& config, QString* errorMessage = nullptr, const VideoMode* mode = nullptr,
                                    QString* note = nullptr) const;
    // the standard the test signal goes out in (Output Standard; Auto: the
    // pattern's own, else the capture Standard)
    VideoMode outputModeForTestSignal(const VrecordConfig& config) const;

    // --screenshots: one frame of the test signal this config sets up
    // (pattern, standard, SD aspect), drawn by ffmpeg from the source and
    // filters the card gets, plus the levels of its test tone
    struct TestSignalStill {
        VideoMode mode;
        QImage picture;          // at the output pane's raster (display aspect)
        Scopes::Frame scope;     // 10-bit 4:2:2, HD halved: as the live scope feed
        QVector<float> peakDb;   // the test tone, a channel
        QVector<float> rmsDb;
        QString outputCaption;   // the running test signal's line on the output pane
        QString inputCaption;    // a card input in this standard, as the input pane shows it
    };
    bool renderTestSignalStill(const VrecordConfig& config, TestSignalStill* still, QString* errorMessage = nullptr) const;

    // managed file playout transport (pause holds the card on the exact frame)
    bool togglePauseFileOutput();
    // relay is back on: stop the file on its exact frame (cued) so the relay
    // gets the output; Play resumes from that frame
    bool haltFileOutputForRelay();
    bool stepFileOutput(int frames, QString* errorMessage = nullptr);
    bool seekFileOutput(double seconds, QString* errorMessage = nullptr);
    bool isFileOutputActive() const;
    bool isFileOutputPaused() const;
    bool isFileOutputCued() const;
    double fileOutputPositionSeconds() const;
    double fileOutputDurationSeconds() const;
    double fileOutputFps() const;
    QString fileOutputDescription() const { return m_playbackDescription; }

    // live input preview: native frame rate straight from the capture
    bool startVideoPreview(const VrecordConfig& config, QString* errorMessage = nullptr);
    // UVC / OS capture devices (DEVICE_INPUT_CHOICE 3): the system's video and
    // audio capture devices, and the modes a video device lists
    bool listUvcDevices(QList<Uvc::Device>* video, QList<Uvc::Device>* audio, QString* errorMessage = nullptr) const;
    QList<Uvc::Mode> listUvcModes(const QString& videoDevice) const;
    // the GV-USB2 direct (macOS): gvusb2-capture, empty when not found
    QString gvusb2CapturePath() const;
    // sticks plugged in, counted without opening one (0: none or no tool)
    int gvusb2DirectCount() const;
    QString ffmpegDeviceList() const;   // ffmpeg -devices
    static Uvc::Settings uvcSettings(const VrecordConfig& config);
    // AJA cards (DEVICE_INPUT_CHOICE 4): vrecord-aja, empty when not found
    QString ajaHelperPath() const;
    // the cards the helper sees (with VRECORD_AJA_SIMULATE=1 also its
    // simulated card, "sim"); *sdk: the NTV2 SDK it was built with
    bool listAjaCards(QList<Aja::Card>* cards, QString* sdk = nullptr, QString* errorMessage = nullptr) const;
    // the chosen AJA input's standard: a vrecord code ("ntsc", "Hi59"),
    // "none" or "unsupported"; empty when it could not be read (*errorMessage
    // says why). While the AJA preview runs on that card: what its capture
    // last reported, so the card is not opened twice
    QString detectAjaInput(const VrecordConfig& config, QString* errorMessage = nullptr) const;
    bool stopVideoPreview();
    bool isVideoPreviewActive() const;
    // the running preview has shown a frame (one (re)starting has not yet)
    bool isVideoPreviewStreaming() const;
    // counts preview starts: a deferred check sees whether it was restarted
    quint64 previewGeneration() const { return m_previewGeneration; }
    // the running preview also drives the card output (relay)
    bool isPreviewRelaying() const { return isVideoPreviewActive() && m_previewRelaying; }
    // the running UVC preview follows a device that changes its frame size
    // while it runs (the GV-USB2 switching PAL/NTSC): it runs on through the
    // change, nothing restarts it (ffmpeg-ma's dshow allow_format_change)
    bool isPreviewFollowingFormat() const { return isVideoPreviewActive() && m_previewUvc && m_previewFollowsFormat; }
    // the bundled ffmpeg's input (demuxer) has this option (asked once per
    // ffmpeg and input); the dshow input's, for short
    bool ffmpegHasDemuxerOption(const QString& demuxer, const QString& option) const;
    bool ffmpegHasDshowOption(const QString& option) const;
    // the scopes' feed for a source (scopeFeedArguments; the self-test): the
    // frames' raster on the feed, the source's rows and VBI rows as the
    // scopes are told, and the ffmpeg filter that makes the frames. Empty
    // filter: no feed. Arguments as scopeFeedArguments'
    struct ScopeFeedPlan {
        int width = 0;
        int height = 0;
        int sourceHeight = 0;
        int vbiRows = 0;
        QString filter;
    };
    static ScopeFeedPlan scopeFeedPlan(int sourceWidth, int sourceHeight, int bits, const QString& vbiCrop = {}, int keptVbiRows = 0);
    // the DeckLink VBI frame's rows above the picture for a capture in this
    // mode: 32 (PAL) or 26 (NTSC) with DECKLINK_VBI_FRAME on and an ffmpeg-ma
    // that has vbi_frame (vrecord patch 0104); 0 for any other mode or with
    // it off
    int deckLinkVbiRows(const VrecordConfig& config, const QString& formatCode) const;
    // what the DeckLink preview's capture last said about the VBI lines the
    // card gives ("VBI frame: the card gives ..."), when it was this card
    QString lastVbiFrameReport(const QString& device) const { return device == m_vbiFrameReportDevice ? m_vbiFrameReport : QString(); }
    // the scopes' feed (the window's ScopeFeed, tcp://127.0.0.1:<port>):
    // the live preview also sends the input's own picture there, unscaled
    // 4:2:2 10-bit, every 2nd frame. Empty: no feed. Takes effect at the
    // next preview start
    void setScopeOutput(const QString& url) { m_scopeUrl = url; }
    QString scopeOutput() const { return m_scopeUrl; }

    static QString deviceForOutput(const VrecordConfig& config);

signals:
    void inputFrame(const QImage& frame);
    void outputFrame(const QImage& frame);
    void inputStatus(const QString& message);
    // the DeckLink preview's frames have a source (true) or not (false)
    void inputSignalPresent(bool present);
    void outputStatus(const QString& message);
    void shellStarted(const QString& mode);
    void shellFinished(const QString& mode, int exitCode, const QString& message);
    // the driver reports a (new) mode on the live input, e.g. "Hp50"
    void inputModeDetected(const QString& formatCode);
    // the live PAL input carries widescreen signalling (WSS): "16/9" or
    // "4/3" (steady for a few reads), with the WSS group in words
    void inputAspectDetected(const QString& aspect, const QString& detail);
    // a UVC device on Auto size opened at a raster not seen before (SD / HD
    // is known now: the display aspect may follow)
    void uvcRasterLearned();
    // a preview starts with the scopes' feed: its frames' raster, and the
    // source's size as far as it is known before ffmpeg opens it; vbiRows:
    // the source's top rows that are VBI lines the scopes read (0: the
    // picture only)
    void scopeFeedStarted(int width, int height, int sourceWidth, int sourceHeight, int bits, int vbiRows);
    // the source's real size: when ffmpeg opened it, and when it switched
    // (PAL 576 <-> NTSC 480 / 486 followed live)
    void scopeSourceChanged(int sourceWidth, int sourceHeight, int vbiRows);
    // UVC preview of an SD raster: the field order the picture shows (idet
    // single-frame votes): "tff", "bff" or "prog", once it is clear
    void uvcFieldOrderDetected(const QString& order, const QString& detail);
    // live input audio levels (dBFS per channel) from the preview / monitor
    void inputAudioLevels(const QVector<float>& peakDb, const QVector<float>& rmsDb);
    // what goes to the card: playout / held frame / test signal audio
    void outputAudioLevels(const QVector<float>& peakDb, const QVector<float>& rmsDb);
    // GUI test signal start finished (it runs off timers, not on a blocked
    // UI thread): ok, or the reason it failed
    void testSignalResult(bool ok, const QString& message);
    // the VBI lines carried into the DeckLink picture: set, refused, released
    void vbiLinesStatus(const QString& message);

private:
    struct MediaInfo {
        double duration = 0.0;
        int width = 0;
        int height = 0;
        int rateNum = 0;
        int rateDen = 1;
        int sarNum = 1;
        int sarDen = 1;
        QString fieldOrder;
        bool highBitDepth = false;   // over 8 bits a sample (10-bit HEVC / ProRes / v210 ...)
        bool hasAudio = false;
        int audioChannels = 0;       // of the first audio stream (the one played out)
    };

    bool startShellSession(const QString& mode, const QStringList& arguments, const VrecordConfig& config, QString* errorMessage);
    void releaseDeckLink();
    QString ffmpegPath() const;
    QString ffprobePath() const;
    bool startUvcPreview(const VrecordConfig& config, QString* errorMessage);
    bool startAjaPreview(const VrecordConfig& config, QString* errorMessage);
    // a line of the AJA preview's helper messages ("vrecord-aja: input Hi59")
    void readAjaMessage(FrameFeed* feed, const QString& line);
    bool startDetachedProgramWithLog(const QString& program, const QStringList& arguments, const QString& logPath, qint64* pid, QString* errorMessage) const;
    QString testSignalPidPath() const;
    QString testSignalLogPath() const;
    bool stopTrackedProcess(const QString& pidFilePath, QString* errorMessage) const;
    bool stopTestSignalInternal(QString* errorMessage);
    void launchManagedTestSignal(quint64 generation, bool retried);
    void verifyManagedTestSignal(quint64 generation, bool retried);
    void failManagedTestSignal(quint64 generation, const QString& message);
    bool launchFileOutputProcess(qint64 frame, bool hold, QString* errorMessage);
    double seekSecondsForFrame(qint64 frame) const;
    qint64 wrapFrame(qint64 frame) const;
    qint64 clampFrame(qint64 frame) const;
    qint64 currentPlaybackFrame() const;
    bool stopManagedFileOutputInternal(QString* errorMessage);
    bool probeMediaFile(const QString& file, MediaInfo* info, QString* errorMessage) const;
    // the mode a file plays out in when auto-detect is on: its own mode if the
    // card has it, else the card's largest raster at the file's frame rate
    VideoMode nativePlayoutMode(const MediaInfo& media, const QString& device, QString* note) const;
    double currentPlaybackSeconds() const;
    bool showPlayFrame(qint64 frame, QString* errorMessage);
    FrameFeed* startFeed(const QString& kind, const QList<FrameFeed::Attempt>& attempts, int width, int height, int delayFrames);
    void stopFeed(QPointer<FrameFeed>& feed);
    void followInputMode(const QString& detected);
    void readWss(const QImage& frame);
    void startSessionMonitor(const VrecordConfig& config, QProcessEnvironment* env);
    void stopSessionMonitor();
    void pollMonitorLevels();
    bool deviceIsFullDuplex(const QString& device) const;
    void claimOutputFromPreview(const QString& outputDevice);
    void releaseOutputClaim();
    VideoMode cardModeForTestSignal(const VrecordConfig& config, const QString& pattern, const QString& device, QString* note) const;
    VideoMode cardModeFor(const VideoMode& wanted, const QString& device, QString* note) const;

    QString m_packageRoot;
    bool m_managedOutputs = false;

    // shell session
    QProcess* m_shellProcess = nullptr;
    QString m_shellMode;

    // input preview
    QPointer<FrameFeed> m_previewFeed;

    QString m_previewDevice;
    QString m_previewFrameCode;       // the mode the pane raster was sized for
    QString m_lastReportedInputMode;
    bool m_previewEnforced = false;   // STANDARD_ENFORCE_CHOICE: no autodetect / relaunch
    bool m_previewUvc = false;        // the preview reads a UVC device, not the card
    bool m_previewAja = false;        // the preview reads an AJA card (vrecord-aja), not a DeckLink card
    QString m_ajaInputState;          // the AJA preview's input as its helper reports it: a code, none, unsupported
    bool m_ajaSignalMissing = false;  // the AJA preview reported "input none" (inputSignalPresent(false) sent)
    QString m_ajaError;               // the AJA preview helper's last error line
    bool m_previewFollowsFormat = false;   // isPreviewFollowingFormat()
    QString m_scopeUrl;                    // setScopeOutput()
    // the scopes' feed output for a source of this raster (announced with
    // scopeFeedStarted); empty when there is no feed
    // bits: the capture's own depth (8: UVC 4:2:2, 10: the DeckLink card's)
    // vbiCrop: the filter that takes the source's VBI frame down to its
    // picture (empty: VideoModes::vbiCropFilter, the VBI pin mode rasters')
    // keptVbiRows: the scopes read the source's VBI rows too, as the preview
    // shows them - sourceHeight is then the whole frame (720x608 / 720x512)
    // and this many of its top rows are VBI lines; 0: the crop takes them off
    QStringList scopeFeedArguments(int sourceWidth, int sourceHeight, int bits, const QString& vbiCrop = {}, int keptVbiRows = 0);
    // a UVC source's raster (opened, or switched while it runs) to the
    // scopes (scopeSourceChanged): the whole frame while their feed keeps
    // the VBI rows, else the picture
    void reportScopeSource(int rasterWidth, int rasterHeight);
    bool m_scopeKeepsVbi = false;     // the running feed keeps the VBI rows
    quint64 m_previewGeneration = 0;  // previewGeneration()
    // WSS rows: the preview pipe carries the input's first 2 lines at full
    // width under the picture (PAL only); stripped before display
    int m_previewWssRows = 0;
    // VBI lines of a DeckLink input into the picture (DECKLINK_VBI_LINE_1-3):
    // held while a DeckLink preview or session uses the card
    std::unique_ptr<DeckLinkVbiLineHold> m_vbiHold;
    std::array<int, 3> m_vbiRequested{{0, 0, 0}};
    void holdVbiLines(const VrecordConfig& config);
    // the DeckLink VBI frame: the card's last report of the VBI lines it
    // gives (lastVbiFrameReport), and on which card
    QString m_vbiFrameReport;
    QString m_vbiFrameReportDevice;
    void releaseVbiLinesIfIdle();
    int m_previewPictureHeight = 0;
    int m_wssFrameCounter = 0;
    QString m_wssCandidate;
    int m_wssStableReads = 0;
    QString m_wssReported;
    VrecordConfig m_previewConfig;
    QTimer* m_inputModeTimer = nullptr;
    // UVC field order: idet's per-frame verdicts in a file, read once a second
    void readFieldVotes();
    QTimer* m_idetTimer = nullptr;
    QString m_idetPath;
    qint64 m_idetOffset = 0;
    QByteArray m_idetPartial;
    QByteArray m_idetVotes;      // the last verdicts: t / b / p (undetermined left out)
    QString m_idetReported;
    // in-pane session monitor
    class PipeFeed* m_monitorFeed = nullptr;
    QTimer* m_monitorLevelsTimer = nullptr;
    QString m_monitorLevelsPath;
    qint64 m_monitorLevelsOffset = 0;
    QByteArray m_levelText;
    QVector<float> m_levelPeak;
    QVector<float> m_levelRms;
    bool m_previewRelaying = false;   // the running preview also drives the output
    bool m_outputClaimed = false;     // playout / test signal owns the output

    // test signal (managed mode)
    QPointer<FrameFeed> m_testSignalFeed;
    struct PendingTestSignal {
        VrecordConfig config;
        VideoMode mode;
        QStringList head;
        QStringList cardOutput;
        QStringList videoFilters;
        QString pattern;
        QString modeNote;
        bool requestedHD = false;
    };
    PendingTestSignal m_pendingSignal;
    QString m_testSignalConnectorNote;   // which connectors the running test signal is on
    QHash<QString, QSize> m_uvcAutoRaster;   // UVC Auto size: the raster each device opened at
    static QString uvcRasterKey(QString device);   // its QSettings key
    quint64 m_testSignalGeneration = 0;   // bumped by every stop: cancels pending steps
    bool m_testSignalStarting = false;
    bool m_orphansSwept = false;

    // file playout
    QPointer<FrameFeed> m_playoutFeed;
    MediaInfo m_playbackMedia;
    VideoMode m_playbackMode;         // what goes to the card
    QString m_playbackFilter;         // conform chain (may be empty)
    bool m_playbackGpuDecode = true;  // -hwaccel first, software decode as the fallback attempt
    QString m_playbackAudioFilter;    // the file pair sent to card channels 1/2 (empty: stereo as is)
    int m_previewWidth = 0;
    int m_previewHeight = 0;
    int m_playbackDelayFrames = 0;
    double m_playbackDuration = 0.0;
    double m_playbackFps = 25.0;
    qint64 m_playbackStartFrame = 0;   // frame the running process started at
    qint64 m_playbackCueFrame = 0;     // held / cued / halted frame
    qint64 m_playbackTotalFrames = 0;  // at the playout rate (0 = unknown)
    bool m_playbackHolding = false;    // paused: a hold process repeats the cue frame
    bool m_testPlaybackActive = false;
    QString m_playbackFile;
    QString m_playbackDevice;
    QString m_playbackDescription;
    VrecordConfig m_playbackConfig;
};
