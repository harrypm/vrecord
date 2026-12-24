#pragma once

#include "BackendController.h"
#include "ComponentStatus.h"

#include <functional>
#include "DeckLinkDiscovery.h"
#include "UpdateManager.h"
#include "VrecordConfig.h"
#include <QCheckBox>
#include <QComboBox>

#include <QMainWindow>
#include <QMap>

class QButtonGroup;
class QFrame;
class QCloseEvent;
class QCheckBox;
class QGroupBox;
class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QPushButton;
class QRadioButton;
class QSlider;
class QTabWidget;
class QTimer;
class VideoView;
class DeckControl;
class QGridLayout;
class QProcess;
class QProgressBar;

class MainWindow : public QMainWindow {
    Q_OBJECT
public:
    explicit MainWindow(const QString& packageRoot, QWidget* parent = nullptr);
    QStringList runSelfTest();
    // one PNG per tab into folder (default settings, never the user's)
    QStringList saveScreenshots(const QString& folder);
    // open on the tab with this title (--tab "Video Preview"); false if none
    bool selectTab(const QString& title);

    // ---- command line (VrecordQt6 --cli ...): the same window, driven by
    // name. Settings go through their controls, actions through the slots the
    // buttons call, so the GUI and the command line cannot differ.
    // MainWindowCli.cpp.
    static void setCliMode(bool enabled);
    // the settings file the window loads (--config / --scratch)
    static void setConfigPathOverride(const QString& path);
    struct CliOptions {
        QString reportPath;    // --report: JSON of every step
        bool verbose = false;  // --verbose: the activity log as it happens
        bool testSignal = false;
        bool scratch = false;
        bool clean = false;    // --clean: delete a scratch run's recordings when every step passed
        QStringList sets;      // --set KEY=VALUE, applied first
    };
    int runCli(const QStringList& command, const CliOptions& options);

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;
    void closeEvent(QCloseEvent* event) override;

private slots:
    void refreshDeckLinkDevices();
    // UVC tab: the system's capture devices, and the chosen device's modes
    void refreshUvcDevices();
    // AJA tab: the AJA cards vrecord-aja sees, and the chosen card's inputs
    void refreshAjaDevices();
    void updateAjaChoices();
    void refreshUvcModes();
    // Audio tab: the system's audio capture devices (+ the DeckLink card)
    void refreshAudioDevices();
    void updateUvcModeChoices();
    void saveConfig();
    void startRecord();
    void startPassthrough();
    bool confirmInputStandard();
    void followInputMode(const QString& formatCode);
    // Standard "Auto" follows the input until a session starts; a standard
    // picked by hand is used as it is (STANDARD_ENFORCE_CHOICE)
    bool standardIsAuto() const;
    QString inputStandard() const;
    // the display aspect for SD (NTSC / PAL): the Aspect choice, or while an
    // HD input holds it at 16/9 the SD aspect that choice replaced
    QString sdAspect() const;
    // whether the input in use is HD: the DeckLink standard, the UVC size
    // (Auto: not known), DV: SD, audio only: not known; *label names it
    bool activeInputHd(bool* known, QString* label = nullptr) const;
    // m_config for the outputs (test signal, file playout): SD is shaped by
    // sdAspect(), so an SD signal is not drawn 16:9 just because the input is HD
    VrecordConfig outputConfig() const;
    void updateStandardState();
    // UVC analog input: follow a switch of standard (stop the preview, set
    // the device's standard, size, rate and field order, start it again)
    void onUvcStandardChanged(int lines);
    void onUvcFieldOrder(const QString& order, const QString& detail);
    void placeUvcControls();   // m_uvcControls under the preview or on the UVC tab
    void onInputAspectDetected(const QString& aspect, const QString& detail);
    void startAudioCheck();
    void startFileOutput();
    void stopAllOutputs();
    void setTestSignalOutput();
    void applyVideoOutputConnection();
    void installUpdateNow();
    void updateDerivedState();

private:
    // MISRC GUI stop link
    void applyMisrcLink();
    void onMisrcStop(const QString& app, const QString& reason);
    bool followsMisrcReason(const QString& reason) const;
    QString recordFinishReason(int exitCode) const;
    void announceRecordStop(const QString& reason, int flushMs = 0);
    // command line: one entry per setting the GUI has (key -> its control)
    struct CliSetting {
        QString key;
        QWidget* widget = nullptr;   // null: DEVICE_INPUT_CHOICE (the radios) / DURATION
        bool frontendOnly = false;   // kept by the frontend, not in the shell's config
    };
    QList<CliSetting> cliSettings() const;
    QString cliValue(const CliSetting& setting);
    QStringList cliChoices(const CliSetting& setting) const;
    bool cliApply(const QString& key, const QString& value, QString* errorMessage);
    int cliCommand(const QStringList& command, class QJsonObject* step);
    int cliSession(const QString& action, double seconds, QJsonObject* step);
    int cliMatrix(double seconds, QJsonObject* step);
    int cliPlan(const QString& path, QJsonObject* step);
    bool cliWait(double seconds, const std::function<bool()>& done = {});
    QStringList cliParityProblems();
    CliOptions m_cli;
    QStringList m_cliErrors;    // error dialogs, printed instead of shown
    int m_cliDepth = 0;
    void buildUi();
    // RS-422 deck control + timecode scan (Decklink page)
    void setDeckControlEnabled(bool enabled);
    void startTimecodeScan();
    void runNextTimecodeScan();
    void finishTimecodeScan();
    // installed-components indicator lights (Config tab)
    void refreshComponents();
    void showComponents(const QVector<ComponentStatus>& components);
    void populateFromConfig();
    void updateRecordTarget();
    void updateBarLabel();
    // codec / container / channel combinations the shell cannot record
    void applyCodecConstraints();
    // HD and larger are 16:9 pictures: the aspect follows unless enforced
    void autoAspectForStandard();
    bool m_lastStandardHd = false;   // autoAspectForStandard: the HD -> SD change
    bool m_aspectEvaluated = false;  // the first SD / HD input of this run was seen
    void syncConfigFromUi();
    // output Standard list: only the modes the selected output device can play
    void updateOutputStandards();
    void populateDeckLinkCombo(const QVector<DeckLinkDeviceInfo>& devices, const QString& selectedValue);
    void rebuildConnectorCombos();
    QComboBox* makeCombo(const QStringList& items);
    QCheckBox* makeCheckBox(const QString& label);
    void updateUvcVbiNote();
    void updateDeckVbiState();
    QLineEdit* makeLineEdit();
    void setComboValue(QComboBox* combo, const QString& value);
    void setChoice(QComboBox* combo, const QString& value, const QString& fallback);
    void labelContainerItems(QComboBox* combo);
    static QString choiceValue(const QComboBox* combo);
    void startPreviewQuietly();
    void updatePreviewButton();
    void appendActivity(const QString& line);
    void setRadioValue(const QString& value);
    QString currentRadioValue() const;
    void applySelectedTheme();
    void showError(const QString& message);
    void togglePreview();
    void togglePlayPause();
    void stepPlayback(int frames);
    void seekToSlider();
    void jumpToFrame(qint64 frame);
    // drag and drop onto the folder / file boxes
    struct DropTarget {
        QLineEdit* target = nullptr;
        bool wantsFolder = false;
    };
    void registerDropTarget(QWidget* widget, QLineEdit* target, bool wantsFolder);
    QString dropPathFor(QObject* watched, const class QMimeData* mime) const;
    QMap<QObject*, DropTarget> m_dropTargets;
    void refreshFeeds();
    void updateTransportUi();
    static QString formatTimecode(qint64 frames, qint64 nominal);
    qint64 fileOutputNominalFps() const;
    qint64 timecodeEditFrame() const;
    void seekToTimecodeEdit();
    void stepTimecodeEdit(int steps);

    VrecordConfig m_config;
    BackendController m_backend;
    QVector<DeckLinkDeviceInfo> m_devices;
    QTabWidget* m_tabs = nullptr;

    QLineEdit* m_idEdit = nullptr;
    QLineEdit* m_dirEdit = nullptr;
    QLineEdit* m_logDirEdit = nullptr;
    QLineEdit* m_playFileEdit = nullptr;
    QLineEdit* m_technicianEdit = nullptr;
    QLineEdit* m_durationHoursEdit = nullptr;
    QLineEdit* m_durationMinutesEdit = nullptr;
    QLineEdit* m_durationSecondsEdit = nullptr;
    QLineEdit* m_prefixEdit = nullptr;
    QLineEdit* m_suffixEdit = nullptr;
    QComboBox* m_deckLinkCombo = nullptr;
    QComboBox* m_videoInputCombo = nullptr;
    QComboBox* m_audioInputCombo = nullptr;
    QComboBox* m_audioMappingCombo = nullptr;
    QComboBox* m_standardCombo = nullptr;
    QComboBox* m_embedLogsCombo = nullptr;
    QComboBox* m_containerCombo = nullptr;
    QComboBox* m_videoCodecCombo = nullptr;
    QComboBox* m_audioCodecCombo = nullptr;
    QComboBox* m_playbackViewCombo = nullptr;
    QComboBox* m_playbackPassCombo = nullptr;
    QComboBox* m_bitDepthCombo = nullptr;
    QComboBox* m_aspectRatioCombo = nullptr;
    QLabel* m_standardStateLabel = nullptr;        // what the Standard is doing: following, locked, set by hand
    QString m_autoStandard;                        // Standard "Auto": the standard the input last locked
    QCheckBox* m_enforceAspectCheck = nullptr;     // ASPECT_ENFORCE_CHOICE
    QComboBox* m_audioBitDepthCombo = nullptr;     // AUDIO_BIT_DEPTH_CHOICE (Decklink)
    QComboBox* m_ffv1SlicesCombo = nullptr;        // FFV1_SLICES_CHOICE (Decklink / UVC, FFV1 only)
    QComboBox* m_audioModeBitDepthCombo = nullptr; // the same choice on the Audio tab
    QString m_enforcedInputNotice;                 // input mode last reported as overridden
    QComboBox* m_dvDeviceCombo = nullptr;
    QComboBox* m_dvContainerCombo = nullptr;
    QComboBox* m_audioDeviceCombo = nullptr;     // text: name, data: AUDIO_DEV_CHOICE (what the script opens)
    bool m_audioListed = false;                  // audio devices enumerated once
    QComboBox* m_audioModeCodecCombo = nullptr;
    QComboBox* m_audioChannelsCombo = nullptr;
    QComboBox* m_audioSampleRateCombo = nullptr;
    // UVC input (DEVICE_INPUT_CHOICE 3)
    QComboBox* m_uvcVideoCombo = nullptr;     // text: name, data: what the API opens
    QComboBox* m_uvcAudioCombo = nullptr;     // first item: none (data empty)
    QComboBox* m_uvcFormatCombo = nullptr;
    QComboBox* m_uvcSizeCombo = nullptr;
    QComboBox* m_uvcRateCombo = nullptr;
    QComboBox* m_uvcScanCombo = nullptr;
    QCheckBox* m_uvcFollowCheck = nullptr;   // follow the input's standard and field order
    QComboBox* m_uvcRecordCombo = nullptr;
    // VBI pin mode (720x608 PAL / 720x512 NTSC: 32 VBI rows above the picture)
    QLabel* m_uvcVbiNote = nullptr;            // what the device offers
    QCheckBox* m_uvcVbiPreviewCheck = nullptr; // UVC_VBI_PREVIEW: the VBI rows in the preview
    QCheckBox* m_uvcVbiAccessCropCheck = nullptr; // UVC_VBI_ACCESS_CROP: picture only in the access MP4
    // DeckLink: VBI lines carried into the picture (DECKLINK_VBI_LINE_1-3)
    QList<QComboBox*> m_deckVbiLineCombos;
    QLabel* m_deckVbiNote = nullptr;
    // DeckLink VBI frame: every VBI line the card gives above the SD picture
    // (ffmpeg-ma's vbi_frame, 720x608 PAL / 720x512 NTSC)
    QCheckBox* m_deckVbiFrameCheck = nullptr;      // DECKLINK_VBI_FRAME
    QCheckBox* m_deckVbiPreviewCheck = nullptr;    // DECKLINK_VBI_PREVIEW: the VBI rows in the preview
    QCheckBox* m_deckVbiAccessCropCheck = nullptr; // DECKLINK_VBI_ACCESS_CROP: picture only in the access MP4
    QLabel* m_deckVbiFrameNote = nullptr;
    class UvcControls* m_uvcControls = nullptr;   // OBS-style device controls
    // the device controls are one widget, shown where it is used: under the
    // input preview (Video Preview tab, Input Mode UVC) or on the UVC tab
    QWidget* m_previewTab = nullptr;
    QWidget* m_uvcTab = nullptr;
    class QVBoxLayout* m_uvcControlsPreviewSlot = nullptr;
    class QVBoxLayout* m_uvcControlsTabSlot = nullptr;
    int m_uvcFollowAnnounced = 0;   // lines last announced as followed live
    // under the input preview: Device Controls (Input Mode UVC) | Scopes
    QTabWidget* m_underPreviewTabs = nullptr;
    class ScopeHub* m_scopeHub = nullptr;     // the scopes' feed and render thread
    class ScopeDock* m_scopeDock = nullptr;   // the Scopes tab
    QList<Uvc::Mode> m_uvcModes;
    QString m_uvcModesDevice;                 // the device m_uvcModes belong to
    bool m_uvcListed = false;                 // devices enumerated once
    // AJA tab (Input Mode AJA)
    QComboBox* m_ajaCardCombo = nullptr;         // text: name, data: AJA_DEVICE_CHOICE (what --device takes)
    QComboBox* m_ajaVideoInputCombo = nullptr;   // AJA_VIDEO_INPUT_CHOICE
    QComboBox* m_ajaAudioInputCombo = nullptr;   // AJA_AUDIO_INPUT_CHOICE
    QComboBox* m_ajaSetupCombo = nullptr;        // AJA_NTSC_SETUP_CHOICE
    QComboBox* m_ajaComponentCombo = nullptr;    // AJA_COMPONENT_LEVELS_CHOICE
    QLabel* m_ajaDetailsLabel = nullptr;         // the chosen card: model, serial, driver, inputs
    QList<Aja::Card> m_ajaCards;
    bool m_ajaListed = false;                    // cards enumerated once
    QComboBox* m_waveformScaleCombo = nullptr;
    QComboBox* m_signalViewCombo = nullptr;
    QComboBox* m_signalIntCombo = nullptr;
    QComboBox* m_monitorAudioCombo = nullptr;
    QComboBox* m_ntsc43SarCombo = nullptr;
    QComboBox* m_ntsc169SarCombo = nullptr;
    QComboBox* m_pal43SarCombo = nullptr;
    QComboBox* m_pal169SarCombo = nullptr;
    QComboBox* m_themeCombo = nullptr;
    QComboBox* m_videoOutputDeviceCombo = nullptr;
    QComboBox* m_videoOutputConnectionCombo = nullptr;
    QComboBox* m_relayDeviceCombo = nullptr;
    QComboBox* m_testPatternCombo = nullptr;
    QComboBox* m_testAudioCombo = nullptr;
    QCheckBox* m_enableSuffixCheck = nullptr;
    QCheckBox* m_mp4Check = nullptr;
    QCheckBox* m_frameMd5Check = nullptr;
    QCheckBox* m_timecodeVttCheck = nullptr;
    QCheckBox* m_qcToolsCheck = nullptr;
    QCheckBox* m_dvOptionSCheck = nullptr;
    QCheckBox* m_dvOptionDCheck = nullptr;
    QCheckBox* m_dvOptionTCheck = nullptr;
    QCheckBox* m_dvOptionTcCheck = nullptr;
    QCheckBox* m_ccVttCheck = nullptr;
    QCheckBox* m_ccSrtCheck = nullptr;
    QCheckBox* m_capToMp4Check = nullptr;
    QCheckBox* m_colorSafeCheck = nullptr;
    QCheckBox* m_invertPhase2Check = nullptr;
    QCheckBox* m_invertPhase4Check = nullptr;
    QCheckBox* m_previewRelayCheck = nullptr;
    QCheckBox* m_testSignalOutputCheck = nullptr;
    QLineEdit* m_mediaIdTypeEdit = nullptr;
    QLineEdit* m_webVttExtraEdit = nullptr;
    QPlainTextEdit* m_ffmpegStatusText = nullptr;
    QPlainTextEdit* m_environmentText = nullptr;
    DeckControl* m_deckControl = nullptr;
    QCheckBox* m_deckControlToggle = nullptr;
    QLabel* m_deckStateLabel = nullptr;
    QLabel* m_deckTimecodeLabel = nullptr;
    QList<QPushButton*> m_deckButtons;
    QPushButton* m_timecodeScanButton = nullptr;
    QPlainTextEdit* m_timecodeScanText = nullptr;
    QStringList m_timecodeScanQueue;
    QProcess* m_timecodeScanProcess = nullptr;
    bool m_timecodeScanResumePreview = false;
    QWidget* m_componentsPanel = nullptr;
    QGridLayout* m_componentsGrid = nullptr;
    QLabel* m_componentsSummary = nullptr;
    QPushButton* m_componentsRecheck = nullptr;
    // updates (Config > Updates)
    QWidget* buildUpdatesPage(QWidget* parent);
    void setUpdateStatus(const QString& text);
    void onUpdateCheckFinished(bool ok, bool available, const UpdateInfo& info, const QString& message);
    void startUpdateDownload(const UpdateInfo& info);
    void onUpdateDownloaded(bool ok, const QString& message);
    UpdateManager* m_updates = nullptr;
    QComboBox* m_updateModeCombo = nullptr;
    QPushButton* m_updateCheckButton = nullptr;
    QPushButton* m_updateInstallButton = nullptr;
    QProgressBar* m_updateProgress = nullptr;
    QLabel* m_updateStatus = nullptr;
    bool m_updateCheckUserInitiated = false;
    bool m_installUpdateOnExit = false;
    bool m_restartAfterUpdate = false;
    QGroupBox* m_dvPackagerBox = nullptr;
    bool m_componentsChecking = false;
    QPlainTextEdit* m_previewInfoText = nullptr;
    QPlainTextEdit* m_outputInfoText = nullptr;
    QPlainTextEdit* m_summaryText = nullptr;
    QPlainTextEdit* m_validationText = nullptr;
    QMap<QString, QRadioButton*> m_inputChoiceRadios;
    QStringList m_selfTestResults;
    bool m_populating = false;
    // false until populateFromConfig() has run: widget signals fired while
    // buildUi() creates the widgets must not copy their defaults over the
    // loaded config (they reset the test pattern / output standard)
    bool m_configLoaded = false;
    bool m_inputSignalMissing = false;   // the DeckLink preview's card reports no source
    QComboBox* m_captureChannelsCombo = nullptr;
    QCheckBox* m_ffplayMonitorCheck = nullptr;
    // MISRC GUI stop link (Config > MISRC GUI; MisrcStopLink.h): link on/off,
    // which of MISRC GUI's stop triggers end vrecord's recording (keys
    // level / dropout / timer / manual / other), and the link's state
    class MisrcStopLink* m_misrcLink = nullptr;
    QCheckBox* m_misrcLinkCheck = nullptr;
    QMap<QString, QCheckBox*> m_misrcStopChecks;
    QLabel* m_misrcLinkStatus = nullptr;
    QString m_recordStopReason;        // why the running record session is being stopped
    qint64 m_recordStartedMs = 0;      // QDateTime ms when the record session started
    bool m_recordStopAnnounced = false;
    QComboBox* m_ffplayAspectCombo = nullptr;
    class LevelMeter* m_outputMeter = nullptr;
    QComboBox* m_monitorPairCombo = nullptr;
    QComboBox* m_outputPairCombo = nullptr;   // file audio pair played to the card's channels 1/2
    class LevelMeter* m_previewMeter = nullptr;
    bool m_outputMirrorsInput = false;
    QComboBox* m_outputStandardCombo = nullptr;
    QComboBox* m_outputScalingCombo = nullptr;
    QComboBox* m_outputRateCombo = nullptr;
    QCheckBox* m_gpuDecodeCheck = nullptr;
    QMap<QString, QStringList> m_outputModeCache;   // device -> its output mode codes
    QMap<QString, QStringList> m_inputModeCache;    // device -> its input mode codes
    QTimer* m_autosaveTimer = nullptr;
    VideoView* m_inputView = nullptr;
    VideoView* m_outputView = nullptr;
    QPlainTextEdit* m_activityText = nullptr;
    QPushButton* m_recordButton = nullptr;
    QLabel* m_barLabel = nullptr;     // bottom bar: output file / status message
    QString m_barStatus;
    QLabel* m_positionLabel = nullptr;
    QFrame* m_counterPanel = nullptr;
    QLineEdit* m_timecodeEdit = nullptr;
    QSlider* m_seekSlider = nullptr;
    QPushButton* m_playPauseButton = nullptr;
    QPushButton* m_previewToggleButton = nullptr;
    QTimer* m_feedTimer = nullptr;
    QTimer* m_timecodeSeekTimer = nullptr;
    bool m_sliderDragging = false;
};
