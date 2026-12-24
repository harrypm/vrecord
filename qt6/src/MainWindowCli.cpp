// The command line of the Qt6 frontend: VrecordQt6 --cli <command> ...
//
// The CLI drives the same window the GUI shows (offscreen): a setting is
// applied by operating its control (combo, check box, text box, radio), an
// action by calling the slot its button calls. The constraints, the derived
// settings, the backend commands and the error handling are therefore those
// of the GUI; runSelfTest checks that every control has a CLI name.
//
// End to end: sessions run the real vrecord backend; --test-signal records
// the shell's built-in test signal (no capture hardware), the session ends
// on its recording time, and the result is probed (ffprobe), decoded in full
// and its side files checked. "run PLAN.json" repeats steps for load tests;
// "matrix" records every codec / container combination the GUI allows.

#include "MainWindow.h"

#include "ComponentStatus.h"
#include "DeckControl.h"
#include "DeckLinkDiscovery.h"
#include "Platform.h"
#include "UpdateManager.h"
#include "UvcCapture.h"
#include "UvcControls.h"
#include "VrecordOptions.h"
#include "scopes/ScopeHub.h"
#include "scopes/ScopeRenderers.h"
#include "scopes/ScopeWidgets.h"

#include <QAbstractButton>
#include <QAbstractItemView>
#include <QAbstractSlider>
#include <QAbstractSpinBox>
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QProcess>
#include <QPushButton>
#include <QRadioButton>
#include <QRegularExpression>
#include <QSet>
#include <QSettings>
#include <QSlider>
#include <QStandardItemModel>
#include <QTimer>

#include <cmath>
#include <cstdio>

namespace {

void out(const QString& line) {
    fprintf(stdout, "%s\n", qPrintable(line));
    fflush(stdout);
}

void err(const QString& line) {
    fprintf(stderr, "%s\n", qPrintable(line));
    fflush(stderr);
}

// the value a combo entry stands for: its data when that is the shell's
// spelling (container, audio codec, device ids), else its text
QString comboValue(const QComboBox* combo, int index) {
    const QVariant data = combo->itemData(index);
    if (data.typeId() == QMetaType::QString && !data.toString().isEmpty()) {
        return data.toString();
    }
    return combo->itemText(index);
}

bool comboItemEnabled(const QComboBox* combo, int index) {
    if (const auto* model = qobject_cast<const QStandardItemModel*>(combo->model())) {
        if (const QStandardItem* item = model->item(index)) {
            return item->isEnabled();
        }
    }
    return true;
}

QString boolText(bool on) {
    return on ? QStringLiteral("true") : QStringLiteral("false");
}

bool parseBool(const QString& value, bool* ok) {
    const QString v = value.trimmed().toLower();
    *ok = true;
    if (v == QLatin1String("true") || v == QLatin1String("on") || v == QLatin1String("yes") || v == QLatin1String("1")) {
        return true;
    }
    if (v == QLatin1String("false") || v == QLatin1String("off") || v == QLatin1String("no") || v == QLatin1String("0")) {
        return false;
    }
    *ok = false;
    return false;
}

// seconds -> "H:M:S" (whole seconds, rounded up: the shell's DURATION)
QString durationText(double seconds) {
    const qint64 s = qint64(std::ceil(seconds));
    return QStringLiteral("%1:%2:%3").arg(s / 3600).arg((s / 60) % 60).arg(s % 60);
}

// what ffprobe reports for each GUI choice
QString expectedVideoCodec(const QString& choice, const QString& bitDepth) {
    if (choice == QLatin1String("Uncompressed Video")) {
        return bitDepth == QLatin1String("8 bit") ? QStringLiteral("rawvideo") : QStringLiteral("v210");
    }
    if (choice == QLatin1String("FFV1 version 3")) return QStringLiteral("ffv1");
    if (choice == QLatin1String("JPEG2000")) return QStringLiteral("jpeg2000");
    if (choice.startsWith(QLatin1String("ProRes"))) return QStringLiteral("prores");
    if (choice == QLatin1String("h264")) return QStringLiteral("h264");
    if (choice == QLatin1String("HuffYUV")) return QStringLiteral("ffvhuff");
    return QString();
}

// the master's picture from a card, a UVC device or the test signal: 4:2:2,
// at the chosen bit depth. The test signal records 10-bit at either depth
// (vrecord's -pix_fmt:v:0 yuv422p10le) unless the codec sets its own format.
// Empty: not checked (the lossy codecs and JPEG2000 / ProRes pick their own)
QStringList expectedPixelFormats(const QString& choice, const QString& bitDepth, bool testSignal) {
    if (choice != QLatin1String("FFV1 version 3") && choice != QLatin1String("HuffYUV") && choice != QLatin1String("Uncompressed Video")) {
        return {};
    }
    const QString eightBit = choice == QLatin1String("Uncompressed Video") ? QStringLiteral("uyvy422") : QStringLiteral("yuv422p");
    if (testSignal) {
        return {eightBit, QStringLiteral("yuv422p10le")};
    }
    return {bitDepth == QLatin1String("8 bit") ? eightBit : QStringLiteral("yuv422p10le")};
}

QString expectedAudioCodec(const QString& choice, const QString& bitDepth) {
    if (choice == QLatin1String("24-bit PCM")) {
        return bitDepth == QLatin1String("16-bit") ? QStringLiteral("pcm_s16le") : QStringLiteral("pcm_s24le");
    }
    if (choice == QLatin1String("24-bit FLAC")) return QStringLiteral("flac");
    if (choice == QLatin1String("AAC")) return QStringLiteral("aac");
    if (choice == QLatin1String("Opus")) return QStringLiteral("opus");
    return QString();
}

QString expectedFormat(const QString& container) {
    if (container == QLatin1String("Matroska")) return QStringLiteral("matroska");
    if (container == QLatin1String("QuickTime") || container == QLatin1String("MP4")) return QStringLiteral("mov");
    if (container == QLatin1String("AVI")) return QStringLiteral("avi");
    if (container == QLatin1String("MXF")) return QStringLiteral("mxf");
    return QString();
}

struct ProbeResult {
    bool ok = false;
    QString error;
    QString format;
    double duration = 0;
    QStringList videoCodecs;
    QString pixelFormat;   // the first video stream's
    QStringList audioCodecs;
    int sampleRate = 0;   // the first audio stream's
    int channels = 0;
};

ProbeResult probe(const QString& ffprobe, const QString& file) {
    ProbeResult result;
    QProcess process;
    process.start(ffprobe, {QStringLiteral("-v"), QStringLiteral("error"), QStringLiteral("-print_format"), QStringLiteral("json"),
                            QStringLiteral("-show_format"), QStringLiteral("-show_streams"), file});
    if (!process.waitForFinished(60000) || process.exitCode() != 0) {
        result.error = QString::fromUtf8(process.readAllStandardError()).trimmed();
        if (result.error.isEmpty()) {
            result.error = QStringLiteral("ffprobe failed");
        }
        return result;
    }
    const QJsonObject root = QJsonDocument::fromJson(process.readAllStandardOutput()).object();
    result.format = root.value(QStringLiteral("format")).toObject().value(QStringLiteral("format_name")).toString();
    result.duration = root.value(QStringLiteral("format")).toObject().value(QStringLiteral("duration")).toString().toDouble();
    for (const QJsonValue& value : root.value(QStringLiteral("streams")).toArray()) {
        const QJsonObject stream = value.toObject();
        const QString type = stream.value(QStringLiteral("codec_type")).toString();
        const QString codec = stream.value(QStringLiteral("codec_name")).toString();
        if (type == QLatin1String("video") && !stream.value(QStringLiteral("disposition")).toObject().value(QStringLiteral("attached_pic")).toInt()) {
            if (result.videoCodecs.isEmpty()) {
                result.pixelFormat = stream.value(QStringLiteral("pix_fmt")).toString();
            }
            result.videoCodecs << codec;
        } else if (type == QLatin1String("audio")) {
            if (result.audioCodecs.isEmpty()) {
                result.sampleRate = stream.value(QStringLiteral("sample_rate")).toString().toInt();
                result.channels = stream.value(QStringLiteral("channels")).toInt();
            }
            result.audioCodecs << codec;
        }
    }
    result.ok = true;
    return result;
}

// the whole file through the decoder: any error fails it
QString decodeErrors(const QString& ffmpeg, const QString& file) {
    QProcess process;
    process.start(ffmpeg, {QStringLiteral("-nostdin"), QStringLiteral("-v"), QStringLiteral("error"), QStringLiteral("-i"), file,
                           QStringLiteral("-map"), QStringLiteral("0:v?"), QStringLiteral("-map"), QStringLiteral("0:a?"),
                           QStringLiteral("-f"), QStringLiteral("null"), QStringLiteral("-")});
    if (!process.waitForFinished(600000)) {
        process.kill();
        return QStringLiteral("decode timed out");
    }
    const QString errors = QString::fromUtf8(process.readAllStandardError()).trimmed();
    if (process.exitCode() != 0) {
        return errors.isEmpty() ? QStringLiteral("decode exit %1").arg(process.exitCode()) : errors.left(400);
    }
    return errors.left(400);
}

struct Checks {
    QJsonArray list;
    bool ok = true;
    void add(const QString& name, bool pass, const QString& detail = QString()) {
        list.append(QJsonObject{{QStringLiteral("check"), name}, {QStringLiteral("ok"), pass}, {QStringLiteral("detail"), detail}});
        ok = ok && pass;
        out(QStringLiteral("    %1 %2%3").arg(pass ? QStringLiteral("ok  ") : QStringLiteral("FAIL"), name,
                                               detail.isEmpty() ? QString() : QStringLiteral(" - %1").arg(detail)));
    }
};

}  // namespace

// ---------------------------------------------------------------- settings

QList<MainWindow::CliSetting> MainWindow::cliSettings() const {
    return {
        {QStringLiteral("ID"), m_idEdit},
        {QStringLiteral("DIR"), m_dirEdit},
        {QStringLiteral("LOGDIR"), m_logDirEdit},
        {QStringLiteral("VRECORD_PLAY_FILE"), m_playFileEdit},
        {QStringLiteral("TECHNICIAN"), m_technicianEdit},
        {QStringLiteral("DURATION"), nullptr},
        {QStringLiteral("DURATION_HOURS"), m_durationHoursEdit},
        {QStringLiteral("DURATION_MINUTES"), m_durationMinutesEdit},
        {QStringLiteral("DURATION_SECONDS"), m_durationSecondsEdit},
        {QStringLiteral("PREFIX"), m_prefixEdit},
        {QStringLiteral("USER_SUFFIX"), m_suffixEdit},
        {QStringLiteral("YES_SUFFIX"), m_enableSuffixCheck},
        {QStringLiteral("DEVICE_INPUT_CHOICE"), nullptr},
        {QStringLiteral("DECKLINK_INPUT_CHOICE"), m_deckLinkCombo},
        {QStringLiteral("VIDEO_INPUT_CHOICE"), m_videoInputCombo},
        {QStringLiteral("AUDIO_INPUT_CHOICE"), m_audioInputCombo},
        {QStringLiteral("AUDIO_MAPPING_CHOICE"), m_audioMappingCombo},
        {QStringLiteral("STANDARD_CHOICE"), m_standardCombo},
        {QStringLiteral("VIDEO_OUTPUT_CONNECTION_CHOICE"), m_videoOutputConnectionCombo},
        {QStringLiteral("EMBED_LOGS_CHOICE"), m_embedLogsCombo},
        {QStringLiteral("CONTAINER_CHOICE"), m_containerCombo},
        {QStringLiteral("VIDEO_CODEC_CHOICE"), m_videoCodecCombo},
        {QStringLiteral("FFV1_SLICES_CHOICE"), m_ffv1SlicesCombo},
        {QStringLiteral("AUDIO_CODEC_CHOICE"), m_audioCodecCombo},
        {QStringLiteral("AUDIO_BIT_DEPTH_CHOICE"), m_audioBitDepthCombo},
        {QStringLiteral("PLAYBACKVIEW_CHOICE"), m_playbackViewCombo},
        {QStringLiteral("PLAYBACKVIEW_CHOICE_PASS"), m_playbackPassCombo},
        {QStringLiteral("VIDEO_BIT_DEPTH_CHOICE"), m_bitDepthCombo},
        {QStringLiteral("ASPECT_RATIO_CHOICE"), m_aspectRatioCombo},
        {QStringLiteral("ASPECT_ENFORCE_CHOICE"), m_enforceAspectCheck},
        {QStringLiteral("DVRESCUE_INPUT_CHOICE"), m_dvDeviceCombo},
        {QStringLiteral("DV_CONTAINER_CHOICE"), m_dvContainerCombo},
        {QStringLiteral("AUDIO_DEV_CHOICE"), m_audioDeviceCombo},
        {QStringLiteral("AUDIO_MODE_CODEC_CHOICE"), m_audioModeCodecCombo},
        {QStringLiteral("AUDIO_MODE_BIT_DEPTH_CHOICE"), m_audioModeBitDepthCombo, true},
        {QStringLiteral("AUDIO_CHANNEL_CHOICE"), m_audioChannelsCombo},
        {QStringLiteral("AUDIO_MODE_SR_CHOICE"), m_audioSampleRateCombo},
        {QStringLiteral("WAVEFORM_SCALE_CHOICE"), m_waveformScaleCombo},
        {QStringLiteral("SIGNAL_VIEW_CHOICE"), m_signalViewCombo},
        {QStringLiteral("SIGNAL_INT_CHOICE"), m_signalIntCombo},
        {QStringLiteral("MONITOR_AUDIO_CHOICE"), m_monitorAudioCombo},
        {QStringLiteral("DECKLINK_AUDIO_CHANNELS_CHOICE"), m_captureChannelsCombo},
        {QStringLiteral("MONITOR_PAIR_CHOICE"), m_monitorPairCombo},
        {QStringLiteral("FFPLAY_MONITOR_CHOICE"), m_ffplayMonitorCheck},
        {QStringLiteral("MISRC_STOP_LINK_CHOICE"), m_misrcLinkCheck},
        {QStringLiteral("MISRC_STOP_ON_LEVEL"), m_misrcStopChecks.value(QStringLiteral("level"))},
        {QStringLiteral("MISRC_STOP_ON_DROPOUT"), m_misrcStopChecks.value(QStringLiteral("dropout"))},
        {QStringLiteral("MISRC_STOP_ON_TIMER"), m_misrcStopChecks.value(QStringLiteral("timer"))},
        {QStringLiteral("MISRC_STOP_ON_MANUAL"), m_misrcStopChecks.value(QStringLiteral("manual"))},
        {QStringLiteral("MISRC_STOP_ON_OTHER"), m_misrcStopChecks.value(QStringLiteral("other"))},
        {QStringLiteral("FFPLAY_VIEW_ASPECT_CHOICE"), m_ffplayAspectCombo},
        {QStringLiteral("NTSC_43_SAR_CHOICE"), m_ntsc43SarCombo},
        {QStringLiteral("NTSC_169_SAR_CHOICE"), m_ntsc169SarCombo},
        {QStringLiteral("PAL_43_SAR_CHOICE"), m_pal43SarCombo},
        {QStringLiteral("PAL_169_SAR_CHOICE"), m_pal169SarCombo},
        {QStringLiteral("THEME_CHOICE"), m_themeCombo},
        {QStringLiteral("VIDEO_OUTPUT_DEVICE_CHOICE"), m_videoOutputDeviceCombo},
        {QStringLiteral("PREVIEW_RELAY_DEV_CHOICE"), m_relayDeviceCombo},
        {QStringLiteral("TEST_SIGNAL_PATTERN_CHOICE"), m_testPatternCombo},
        {QStringLiteral("TEST_SIGNAL_AUDIO_CHOICE"), m_testAudioCombo},
        {QStringLiteral("MP4_CHOICE"), m_mp4Check},
        {QStringLiteral("FRAMEMD5_CHOICE"), m_frameMd5Check},
        {QStringLiteral("TIMECODEVTT_CHOICE"), m_timecodeVttCheck},
        {QStringLiteral("QCTOOLSXML_V2_CHOICE"), m_qcToolsCheck},
        {QStringLiteral("DV_RESCUE_OPTION_S"), m_dvOptionSCheck},
        {QStringLiteral("DV_RESCUE_OPTION_D"), m_dvOptionDCheck},
        {QStringLiteral("DV_RESCUE_OPTION_T"), m_dvOptionTCheck},
        {QStringLiteral("DV_RESCUE_OPTION_TC"), m_dvOptionTcCheck},
        {QStringLiteral("CC2VTT"), m_ccVttCheck},
        {QStringLiteral("CC2SRT"), m_ccSrtCheck},
        {QStringLiteral("CAP2MP4"), m_capToMp4Check},
        {QStringLiteral("COLOR_SAFE"), m_colorSafeCheck},
        {QStringLiteral("INVERT_PHASE_2"), m_invertPhase2Check},
        {QStringLiteral("INVERT_PHASE_4"), m_invertPhase4Check},
        {QStringLiteral("PREVIEW_RELAY_CHOICE"), m_previewRelayCheck},
        {QStringLiteral("OUTPUT_STANDARD_CHOICE"), m_outputStandardCombo},
        {QStringLiteral("OUTPUT_SCALING_CHOICE"), m_outputScalingCombo},
        {QStringLiteral("OUTPUT_RATE_CONVERSION_CHOICE"), m_outputRateCombo},
        {QStringLiteral("OUTPUT_GPU_DECODE_CHOICE"), m_gpuDecodeCheck},
        {QStringLiteral("OUTPUT_PAIR_CHOICE"), m_outputPairCombo},
        {QStringLiteral("UVC_VIDEO_DEVICE"), m_uvcVideoCombo},
        {QStringLiteral("UVC_AUDIO_DEVICE"), m_uvcAudioCombo},
        {QStringLiteral("UVC_FORMAT_CHOICE"), m_uvcFormatCombo},
        {QStringLiteral("UVC_SIZE_CHOICE"), m_uvcSizeCombo},
        {QStringLiteral("UVC_FPS_CHOICE"), m_uvcRateCombo},
        {QStringLiteral("UVC_SCAN_CHOICE"), m_uvcScanCombo},
        {QStringLiteral("UVC_RECORD_CHOICE"), m_uvcRecordCombo},
        {QStringLiteral("UVC_VBI_PREVIEW"), m_uvcVbiPreviewCheck},
        {QStringLiteral("UVC_VBI_ACCESS_CROP"), m_uvcVbiAccessCropCheck},
        {QStringLiteral("DECKLINK_VBI_LINE_1"), m_deckVbiLineCombos.value(0)},
        {QStringLiteral("DECKLINK_VBI_LINE_2"), m_deckVbiLineCombos.value(1)},
        {QStringLiteral("DECKLINK_VBI_LINE_3"), m_deckVbiLineCombos.value(2)},
        {QStringLiteral("DECKLINK_VBI_FRAME"), m_deckVbiFrameCheck},
        {QStringLiteral("DECKLINK_VBI_PREVIEW"), m_deckVbiPreviewCheck},
        {QStringLiteral("DECKLINK_VBI_ACCESS_CROP"), m_deckVbiAccessCropCheck},
        {QStringLiteral("AJA_DEVICE_CHOICE"), m_ajaCardCombo},
        {QStringLiteral("AJA_VIDEO_INPUT_CHOICE"), m_ajaVideoInputCombo},
        {QStringLiteral("AJA_AUDIO_INPUT_CHOICE"), m_ajaAudioInputCombo},
        {QStringLiteral("AJA_NTSC_SETUP_CHOICE"), m_ajaSetupCombo},
        {QStringLiteral("AJA_COMPONENT_LEVELS_CHOICE"), m_ajaComponentCombo},
        {QStringLiteral("TEST_SIGNAL_OUTPUT_CHOICE"), m_testSignalOutputCheck},
        {QStringLiteral("MEDIA_ID_TYPE"), m_mediaIdTypeEdit},
        {QStringLiteral("WEBVTT_EXTRA"), m_webVttExtraEdit},
        // kept by the frontend (its own settings), not in the shell's config
        {QStringLiteral("UVC_FOLLOW_SIGNAL"), m_uvcFollowCheck, true},
        {QStringLiteral("DECK_CONTROL"), m_deckControlToggle, true},
        {QStringLiteral("UPDATE_MODE"), m_updateModeCombo, true},
    };
}

QString MainWindow::cliValue(const CliSetting& setting) {
    syncConfigFromUi();
    if (setting.key == QLatin1String("DURATION")) {
        return durationText(m_durationHoursEdit->text().toDouble() * 3600 + m_durationMinutesEdit->text().toDouble() * 60
                            + m_durationSecondsEdit->text().toDouble());
    }
    if (setting.key == QLatin1String("STANDARD_CHOICE") && standardIsAuto()) {
        return QStringLiteral("Auto");   // the config holds the standard Auto last followed
    }
    if (!setting.frontendOnly) {
        return m_config.value(setting.key);
    }
    if (auto* combo = qobject_cast<QComboBox*>(setting.widget)) {
        return combo->currentText();
    }
    if (auto* check = qobject_cast<QCheckBox*>(setting.widget)) {
        return boolText(check->isChecked());
    }
    return QString();
}

QStringList MainWindow::cliChoices(const CliSetting& setting) const {
    QStringList choices;
    if (setting.key == QLatin1String("DEVICE_INPUT_CHOICE")) {
        for (auto it = m_inputChoiceRadios.cbegin(); it != m_inputChoiceRadios.cend(); ++it) {
            choices << QStringLiteral("%1 (%2)").arg(it.key(), it.value()->text());
        }
    } else if (setting.key == QLatin1String("DURATION")) {
        choices << QStringLiteral("H:M:S or seconds");
    } else if (auto* combo = qobject_cast<QComboBox*>(setting.widget)) {
        for (int i = 0; i < combo->count(); ++i) {
            QString entry = setting.frontendOnly ? combo->itemText(i) : comboValue(combo, i);
            if (!comboItemEnabled(combo, i)) {
                entry += QStringLiteral(" [not available now]");
            }
            choices << entry;
        }
    } else if (qobject_cast<QCheckBox*>(setting.widget)) {
        choices << QStringLiteral("true") << QStringLiteral("false");
    } else if (qobject_cast<QLineEdit*>(setting.widget)) {
        choices << QStringLiteral("text");
    }
    return choices;
}

// a setting as the GUI user sets it: through its control, so every handler
// (constraints, preview restarts, derived settings) runs as for a click
bool MainWindow::cliApply(const QString& key, const QString& value, QString* errorMessage) {
    const auto fail = [errorMessage](const QString& text) {
        if (errorMessage) {
            *errorMessage = text;
        }
        return false;
    };
    const QList<CliSetting> settings = cliSettings();
    const auto found = std::find_if(settings.cbegin(), settings.cend(), [&key](const CliSetting& s) { return s.key == key; });
    if (found == settings.cend()) {
        return fail(QStringLiteral("unknown setting %1 (\"settings\" lists them)").arg(key));
    }
    const CliSetting setting = *found;
    if (key == QLatin1String("AUDIO_DEV_CHOICE") && !m_audioListed) {
        refreshAudioDevices();   // as opening the Audio tab does
    }
    if (key == QLatin1String("AJA_DEVICE_CHOICE") && !m_ajaListed) {
        refreshAjaDevices();     // as opening the AJA tab does
    }
    const int activityBefore = m_activityText ? m_activityText->blockCount() : 0;
    QString expected = value;

    if (key == QLatin1String("DURATION")) {
        static const QRegularExpression hms(QStringLiteral("^(\\d+):(\\d{1,2}):(\\d{1,2})$"));
        const auto match = hms.match(value.trimmed());
        bool numeric = false;
        const double seconds = value.toDouble(&numeric);
        double total = 0;
        if (match.hasMatch()) {
            total = match.captured(1).toDouble() * 3600 + match.captured(2).toDouble() * 60 + match.captured(3).toDouble();
        } else if (numeric && seconds >= 0) {
            total = seconds;
        } else if (!value.trimmed().isEmpty()) {
            return fail(QStringLiteral("DURATION: \"%1\" is neither H:M:S nor seconds").arg(value));
        }
        const qint64 s = qint64(std::ceil(total));
        m_durationHoursEdit->setText(total > 0 ? QString::number(s / 3600) : QString());
        m_durationMinutesEdit->setText(total > 0 ? QString::number((s / 60) % 60) : QString());
        m_durationSecondsEdit->setText(total > 0 ? QString::number(s % 60) : QString());
        for (QLineEdit* edit : {m_durationHoursEdit, m_durationMinutesEdit, m_durationSecondsEdit}) {
            emit edit->editingFinished();
        }
        updateDerivedState();
        return true;
    }
    if (key == QLatin1String("DEVICE_INPUT_CHOICE")) {
        QRadioButton* radio = m_inputChoiceRadios.value(value);
        if (!radio) {
            return fail(QStringLiteral("DEVICE_INPUT_CHOICE: one of %1").arg(cliChoices(setting).join(QStringLiteral(", "))));
        }
        if (!radio->isEnabled()) {
            return fail(QStringLiteral("input %1 is not available").arg(radio->text()));
        }
        if (!radio->isChecked()) {
            radio->click();
        }
    } else if (auto* combo = qobject_cast<QComboBox*>(setting.widget)) {
        int index = -1;
        for (int i = 0; i < combo->count() && index < 0; ++i) {
            if (comboValue(combo, i) == value || combo->itemText(i) == value) {
                index = i;
            }
        }
        for (int i = 0; i < combo->count() && index < 0; ++i) {
            if (comboValue(combo, i).compare(value, Qt::CaseInsensitive) == 0 || combo->itemText(i).compare(value, Qt::CaseInsensitive) == 0) {
                index = i;
            }
        }
        if (index < 0) {
            return fail(QStringLiteral("%1: \"%2\" is not offered; one of: %3").arg(key, value, cliChoices(setting).join(QStringLiteral(" | "))));
        }
        if (!combo->isEnabled()) {
            return fail(QStringLiteral("%1 is disabled in the GUI with the current settings").arg(key));
        }
        if (!comboItemEnabled(combo, index)) {
            return fail(QStringLiteral("%1 \"%2\" is not available with the current settings (%3)")
                            .arg(key, combo->itemText(index), combo->toolTip().replace(QLatin1Char('\n'), QLatin1Char(' '))));
        }
        expected = setting.frontendOnly ? combo->itemText(index) : comboValue(combo, index);
        if (combo->currentIndex() != index) {
            combo->setCurrentIndex(index);
            emit combo->activated(index);
        }
    } else if (auto* check = qobject_cast<QCheckBox*>(setting.widget)) {
        bool ok = false;
        const bool on = parseBool(value, &ok);
        if (!ok) {
            return fail(QStringLiteral("%1: true or false").arg(key));
        }
        if (!check->isEnabled()) {
            return fail(QStringLiteral("%1 is disabled in the GUI with the current settings").arg(key));
        }
        expected = boolText(on);
        if (check->isChecked() != on) {
            check->click();
        }
    } else if (auto* edit = qobject_cast<QLineEdit*>(setting.widget)) {
        edit->setText(value);
        emit edit->editingFinished();
        expected = value.trimmed();
    } else {
        return fail(QStringLiteral("%1 cannot be set").arg(key));
    }
    QCoreApplication::processEvents();
    updateDerivedState();
    const QString actual = cliValue(setting);
    if (actual != expected) {
        QStringList why;
        if (m_activityText) {
            const QStringList lines = m_activityText->toPlainText().split(QLatin1Char('\n'));
            why = lines.mid(activityBefore);
        }
        return fail(QStringLiteral("%1: the GUI kept \"%2\" instead of \"%3\"%4").arg(key, actual, expected,
                                                                                       why.isEmpty() ? QString() : QStringLiteral(" (%1)").arg(why.join(QStringLiteral("; ")))));
    }
    return true;
}

// ---------------------------------------------------------------- commands (the table)

namespace {
struct CommandHelp {
    const char* name;
    const char* usage;
    const char* help;
};
const CommandHelp kCommands[] = {
    {"settings", "settings [KEY...]", "every setting: its value and the values the GUI offers now"},
    {"get", "get KEY", "one setting's value"},
    {"set", "set KEY=VALUE...", "set through the GUI's controls (refused like the GUI refuses)"},
    {"save", "save", "Save Settings"},
    {"summary", "summary", "the Summary and Validation panels"},
    {"devices", "devices", "Refresh Devices: the DeckLink devices"},
    {"uvc-devices", "uvc-devices", "the UVC capture devices and the chosen one's modes"},
    {"aja-devices", "aja-devices", "the AJA cards (inputs, audio, driver) and what the chosen input carries"},
    {"audio-devices", "audio-devices", "the Audio tab's devices (audio-only input)"},
    {"uvc-controls", "uvc-controls [NAME=VALUE...]", "the UVC device's controls: list, or set by name"},
    {"uvc-reset", "uvc-reset", "UVC device controls to their defaults"},
    {"record", "record [SECONDS]", "Record (SECONDS: the recording time), then verify the file"},
    {"passthrough", "passthrough SECONDS", "Passthrough for SECONDS"},
    {"audio-check", "audio-check SECONDS", "Audio Check for SECONDS"},
    {"preview", "preview SECONDS", "the live input preview for SECONDS: frames received"},
    {"scopes", "scopes SECONDS", "the preview with the scopes' feed for SECONDS: frames and levels received, and one image of each scope saved in the recording folder"},
    {"scope-settings", "scope-settings [NAME=VALUE...]", "the scopes: list every setting, or set by name (enabled, group, group.layout, PANEL.SETTING and PANEL.popped; PANEL = mini, group1-group4)"},
    {"play-file", "play-file [FILE] [SECONDS]", "Play File to Output (for SECONDS, then stopped)"},
    {"pause", "pause", "the playout's pause / resume button"},
    {"step", "step FRAMES", "the playout step buttons (-100, -1, 1, 100 ...)"},
    {"seek", "seek TIMECODE", "the playout timecode box (HH:MM:SS:FF)"},
    {"stop-output", "stop-output", "Stop Output"},
    {"test-signal", "test-signal on|off", "the Test signal output check box"},
    {"apply-connector", "apply-connector", "apply the Video Output connector"},
    {"deck", "deck VERB [PARAM]", "RS-422 deck: play, stop, rewind, fastforward, stepforward, stepback, eject, gototimecode TC ..."},
    {"timecode-scan", "timecode-scan", "Scan timecode types"},
    {"components", "components", "the installed components (Config tab)"},
    {"update-check", "update-check", "Check for updates"},
    {"update-install", "update-install", "Install and restart"},
    {"wait", "wait SECONDS", "wait (plans)"},
    {"run", "run PLAN.json", "run a plan of steps (repeat for load tests)"},
    {"matrix", "matrix [SECONDS]", "record every codec x container x audio the GUI offers and verify each"},
    {"parity", "parity", "list GUI controls without a command-line name (none: in parity)"},
    {"help", "help", "this list"},
};
}  // namespace

// ---------------------------------------------------------------- parity

// every control of the window has a command-line name: a setting (bound in
// cliSettings) or an action (the cliAction property its button carries)
QStringList MainWindow::cliParityProblems() {
    QStringList problems;
    QSet<QWidget*> bound;
    QSet<QString> keys;
    for (const CliSetting& setting : cliSettings()) {
        if (setting.widget) {
            bound.insert(setting.widget);
        }
        keys.insert(setting.key);
    }
    for (QRadioButton* radio : m_inputChoiceRadios) {
        bound.insert(radio);
    }
    // every key the GUI writes to the config is settable (the names of the
    // chosen UVC devices and AJA card and the file-play auto flag follow
    // other controls, and STANDARD_ENFORCE_CHOICE is the Standard being Auto
    // or picked by hand)
    const QSet<QString> derived{QStringLiteral("UVC_VIDEO_DEVICE_NAME"), QStringLiteral("UVC_AUDIO_DEVICE_NAME"), QStringLiteral("AJA_DEVICE_NAME"),
                                QStringLiteral("FILEPLAY_AUTO_CHOICE"), QStringLiteral("STANDARD_ENFORCE_CHOICE")};
    VrecordConfig saved = m_config;
    m_config.values.clear();
    const bool loaded = m_configLoaded;
    m_configLoaded = true;
    syncConfigFromUi();
    const QStringList written = m_config.values.keys();
    m_config = saved;
    m_configLoaded = loaded;
    for (const QString& key : written) {
        if (!keys.contains(key) && !derived.contains(key)) {
            problems << QStringLiteral("setting %1 has no command-line name").arg(key);
        }
    }
    // a button's cliAction has to be a command of the table
    QSet<QString> actions;
    for (const CommandHelp& command : kCommands) {
        actions.insert(QString::fromLatin1(command.name));
    }
    const QList<QWidget*> widgets = findChildren<QWidget*>();
    for (QWidget* w : widgets) {
        const bool interactive = qobject_cast<QAbstractButton*>(w) || qobject_cast<QComboBox*>(w) || qobject_cast<QAbstractSlider*>(w)
                                 || qobject_cast<QAbstractSpinBox*>(w)
                                 || (qobject_cast<QLineEdit*>(w) && !static_cast<QLineEdit*>(w)->isReadOnly());
        if (!interactive || w->isHidden() || bound.contains(w)) {
            continue;
        }
        // parts of another control (a combo's line edit, a spin box's), the
        // tab bar's scroll buttons, and the UVC panel's per-device controls
        // (uvc-controls lists and sets those by name)
        bool inner = false;
        for (QWidget* p = w->parentWidget(); p && p != this; p = p->parentWidget()) {
            if (qobject_cast<QComboBox*>(p) || qobject_cast<QAbstractSpinBox*>(p) || qobject_cast<QAbstractItemView*>(p)
                || p->inherits("QTabBar") || (p == m_uvcControls && w->property("cliAction").toString().isEmpty())
                // the scope panels' controls: scope-settings lists and sets them by name
                || (p == m_scopeDock && w->property("cliAction").toString().isEmpty())) {
                inner = true;
                break;
            }
        }
        if (inner || w->inherits("QTabBar") || w->inherits("QToolButton") || w->inherits("QScrollBar")) {
            continue;
        }
        const QString action = w->property("cliAction").toString();
        if (action.isEmpty()) {
            const auto* button = qobject_cast<QAbstractButton*>(w);
            problems << QStringLiteral("control without a command-line name: %1 \"%2\"")
                            .arg(QString::fromLatin1(w->metaObject()->className()),
                                 button ? (button->text().isEmpty() ? button->toolTip() : button->text()) : w->toolTip().left(60));
        } else if (!action.startsWith(QLatin1String("set ")) && !actions.contains(action)) {
            problems << QStringLiteral("action %1 is not a command").arg(action);
        }
    }
    return problems;
}

// ---------------------------------------------------------------- helpers

bool MainWindow::cliWait(double seconds, const std::function<bool()>& done) {
    QEventLoop loop;
    QTimer poll;
    poll.setInterval(50);
    QElapsedTimer clock;
    clock.start();
    bool finished = false;
    QObject::connect(&poll, &QTimer::timeout, &loop, [&] {
        if (done && done()) {
            finished = true;
            loop.quit();
        } else if (seconds >= 0 && clock.elapsed() >= qint64(seconds * 1000)) {
            loop.quit();
        }
    });
    poll.start();
    loop.exec();
    return finished;
}

// Record / Passthrough / Audio Check, through the slots the buttons call
int MainWindow::cliSession(const QString& action, double seconds, QJsonObject* step) {
    Checks checks;
    if (action == QLatin1String("record")) {
        if (seconds > 0) {
            QString error;
            if (!cliApply(QStringLiteral("DURATION"), QString::number(seconds), &error)) {
                checks.add(QStringLiteral("recording time set"), false, error);
                step->insert(QStringLiteral("checks"), checks.list);
                return 1;
            }
        } else if (cliValue({QStringLiteral("DURATION")}) == QLatin1String("0:0:0")) {
            checks.add(QStringLiteral("recording time"), false, QStringLiteral("give SECONDS or set DURATION: an unattended recording needs an end"));
            step->insert(QStringLiteral("checks"), checks.list);
            return 1;
        }
    } else if (seconds <= 0) {
        checks.add(QStringLiteral("session time"), false, QStringLiteral("%1 needs SECONDS").arg(action));
        step->insert(QStringLiteral("checks"), checks.list);
        return 1;
    }
    syncConfigFromUi();
    const VrecordConfig before = m_config;
    const QString output = QDir::fromNativeSeparators(m_config.outputFilename());
    const QDateTime started = QDateTime::currentDateTime();
    m_cliErrors.clear();

    int exitCode = -2;
    QString finishMessage;
    const QMetaObject::Connection finished = connect(&m_backend, &BackendController::shellFinished, this,
                                                     [&](const QString&, int code, const QString& message) {
        exitCode = code;
        finishMessage = message;
    });
    if (action == QLatin1String("record")) {
        startRecord();
    } else if (action == QLatin1String("passthrough")) {
        startPassthrough();
    } else {
        startAudioCheck();
    }
    const bool running = m_backend.isShellRunning() || exitCode != -2;
    checks.add(QStringLiteral("%1 session started").arg(action), running, m_cliErrors.join(QStringLiteral("; ")));
    if (running) {
        const double limit = action == QLatin1String("record")
            ? (seconds > 0 ? seconds : 24 * 3600.0) + 120   // the shell ends it on its recording time
            : seconds;
        cliWait(limit, [&] { return exitCode != -2; });
        if (exitCode == -2) {
            // Passthrough / Audio Check: closed as the user closes the player
            m_backend.stopShell();
            cliWait(30, [&] { return exitCode != -2; });
            if (action == QLatin1String("record")) {
                checks.add(QStringLiteral("recording ended on its recording time"), false, QStringLiteral("stopped after %1 s").arg(limit));
            }
        }
        const bool stoppedByUs = action != QLatin1String("record");
        checks.add(QStringLiteral("backend exit status"), exitCode == 0 || (stoppedByUs && exitCode >= 0),
                   QStringLiteral("exit %1%2").arg(exitCode).arg(exitCode == 0 ? QString() : QStringLiteral(": %1").arg(finishMessage.simplified().left(300))));
    }
    disconnect(finished);
    step->insert(QStringLiteral("backendLog"), m_backend.shellLogPath());
    if (action == QLatin1String("record") && running) {
        const QString warning = BackendController::sessionSignalWarning(m_backend.shellLogPath());
        checks.add(QStringLiteral("input signal"), warning.isEmpty(), warning.isEmpty() ? QStringLiteral("no loss reported") : warning);
    }

    if (action == QLatin1String("record") && running) {
        const QFileInfo file(output);
        const bool audioOnly = before.value(QStringLiteral("DEVICE_INPUT_CHOICE")) == QLatin1String("2");
        checks.add(QStringLiteral("recording written"), file.exists() && file.size() > 0, output);
        step->insert(QStringLiteral("output"), output);
        if (file.exists()) {
            const ProbeResult probed = probe(m_backend.ffprobeExecutable(), output);
            checks.add(QStringLiteral("ffprobe reads it"), probed.ok, probed.error);
            if (probed.ok && audioOnly) {
                // audio-only: a WAV / FLAC file of the Audio tab's choices
                const QString codecChoice = before.value(QStringLiteral("AUDIO_MODE_CODEC_CHOICE"));
                const QString wantFormat = codecChoice == QLatin1String("24-bit FLAC") ? QStringLiteral("flac") : QStringLiteral("wav");
                checks.add(QStringLiteral("format %1").arg(wantFormat), probed.format == wantFormat, probed.format);
                checks.add(QStringLiteral("no video"), probed.videoCodecs.isEmpty(), probed.videoCodecs.join(QStringLiteral(",")));
                const QString wantAudio = expectedAudioCodec(codecChoice, before.value(QStringLiteral("AUDIO_BIT_DEPTH_CHOICE")));
                checks.add(QStringLiteral("audio %1 %2").arg(codecChoice, before.value(QStringLiteral("AUDIO_BIT_DEPTH_CHOICE"))),
                           probed.audioCodecs == QStringList{wantAudio}, probed.audioCodecs.join(QStringLiteral(",")));
                const QString device = before.value(QStringLiteral("AUDIO_DEV_CHOICE"));
                const QString rateChoice = before.value(QStringLiteral("AUDIO_MODE_SR_CHOICE"));
#if defined(Q_OS_WIN)
                const bool card = device == QLatin1String("Blackmagic");
#else
                const bool card = device.contains(QLatin1String("Blackmagic"));
#endif
                const int wantRate = card ? 48000   // the card records 48 kHz (the script ignores the rate)
                                     : rateChoice == QLatin1String("96 kHz") ? 96000
                                     : rateChoice == QLatin1String("44.1 kHz") ? 44100 : 48000;
                checks.add(QStringLiteral("sample rate %1").arg(wantRate), probed.sampleRate == wantRate, QString::number(probed.sampleRate));
                const int wantChannels = before.value(QStringLiteral("AUDIO_CHANNEL_CHOICE")) == QLatin1String("Mono") ? 1 : 2;
                checks.add(QStringLiteral("channels %1").arg(wantChannels), probed.channels == wantChannels, QString::number(probed.channels));
                if (seconds > 0) {
                    checks.add(QStringLiteral("duration %1 s").arg(seconds), std::abs(probed.duration - seconds) <= 1.0,
                               QString::number(probed.duration, 'f', 3));
                }
                step->insert(QStringLiteral("format"), probed.format);
                step->insert(QStringLiteral("duration"), probed.duration);
                step->insert(QStringLiteral("probedAudio"), probed.audioCodecs.join(QStringLiteral(",")));
                step->insert(QStringLiteral("sampleRate"), probed.sampleRate);
                step->insert(QStringLiteral("channels"), probed.channels);
            } else if (probed.ok) {
                const QString container = before.value(QStringLiteral("CONTAINER_CHOICE"));
                const QString wantFormat = expectedFormat(container);
                checks.add(QStringLiteral("container %1").arg(container), probed.format.contains(wantFormat), probed.format);
                const QString wantVideo = expectedVideoCodec(before.value(QStringLiteral("VIDEO_CODEC_CHOICE")),
                                                             before.value(QStringLiteral("VIDEO_BIT_DEPTH_CHOICE")));
                // UVC Stream copy keeps the device's own stream (mjpeg, raw
                // yuyv ...), not the Decklink tab's codec
                const bool streamCopy = before.value(QStringLiteral("DEVICE_INPUT_CHOICE")) == QLatin1String("3")
                                        && before.value(QStringLiteral("UVC_RECORD_CHOICE")) == QLatin1String("Stream copy");
                if (streamCopy) {
                    checks.add(QStringLiteral("video stream copy"), !probed.videoCodecs.isEmpty(), probed.videoCodecs.join(QStringLiteral(",")));
                } else {
                    checks.add(QStringLiteral("video %1").arg(before.value(QStringLiteral("VIDEO_CODEC_CHOICE"))),
                               probed.videoCodecs.value(0) == wantVideo, probed.videoCodecs.join(QStringLiteral(",")));
                    // 4:2:2 as the card gives it: an 8-bit master once came
                    // out 4:2:0 when the access MP4's yuv420p won ffmpeg's
                    // format negotiation for the whole split
                    const QString inputChoice = before.value(QStringLiteral("DEVICE_INPUT_CHOICE"));
                    const bool testSignal = BackendController::sessionTestSignal();
                    const QString bitDepth = before.value(QStringLiteral("VIDEO_BIT_DEPTH_CHOICE"));
                    const QStringList wantPixel = expectedPixelFormats(before.value(QStringLiteral("VIDEO_CODEC_CHOICE")), bitDepth, testSignal);
                    if (!wantPixel.isEmpty() && (testSignal || inputChoice == QLatin1String("0") || inputChoice == QLatin1String("3")
                                                 || inputChoice == QLatin1String("4"))) {
                        checks.add(testSignal ? QStringLiteral("picture 4:2:2") : QStringLiteral("picture 4:2:2, %1").arg(bitDepth),
                                   wantPixel.contains(probed.pixelFormat), probed.pixelFormat);
                    }
                    step->insert(QStringLiteral("probedPixelFormat"), probed.pixelFormat);
                }
                const QString wantAudio = expectedAudioCodec(before.value(QStringLiteral("AUDIO_CODEC_CHOICE")),
                                                             before.value(QStringLiteral("AUDIO_BIT_DEPTH_CHOICE")));
                checks.add(QStringLiteral("audio %1").arg(before.value(QStringLiteral("AUDIO_CODEC_CHOICE"))),
                           !probed.audioCodecs.isEmpty() && probed.audioCodecs.contains(wantAudio), probed.audioCodecs.join(QStringLiteral(",")));
                if (seconds > 0) {
                    checks.add(QStringLiteral("duration %1 s").arg(seconds), std::abs(probed.duration - seconds) <= 1.0,
                               QString::number(probed.duration, 'f', 3));
                }
                step->insert(QStringLiteral("format"), probed.format);
                step->insert(QStringLiteral("duration"), probed.duration);
                step->insert(QStringLiteral("probedVideo"), probed.videoCodecs.join(QStringLiteral(",")));
                step->insert(QStringLiteral("probedAudio"), probed.audioCodecs.join(QStringLiteral(",")));
            }
            const QString decode = decodeErrors(m_backend.ffmpegExecutable(), output);
            checks.add(QStringLiteral("decodes without errors"), decode.isEmpty(), decode);
        }
        // side files, as chosen (an audio-only recording has none)
        const QString base = QFileInfo(output).completeBaseName();
        const QString dir = QFileInfo(output).absolutePath();
        const QString logDir = before.value(QStringLiteral("LOGDIR")).isEmpty() ? dir : before.value(QStringLiteral("LOGDIR"));
        if (!audioOnly && before.value(QStringLiteral("MP4_CHOICE")) == QLatin1String("true")) {
            // an MP4 recording's access copy is NAME_access.mp4 (the shell
            // never lets it overwrite the recording)
            const QString mp4 = QDir(dir).filePath(base + (output.endsWith(QLatin1String(".mp4")) ? QStringLiteral("_access.mp4") : QStringLiteral(".mp4")));
            const bool exists = QFileInfo(mp4).size() > 0;
            checks.add(QStringLiteral("access MP4"), exists && decodeErrors(m_backend.ffmpegExecutable(), mp4).isEmpty(), mp4);
        }
        if (!audioOnly && before.value(QStringLiteral("FRAMEMD5_CHOICE")) == QLatin1String("true")) {
            const QString md5 = QDir(logDir).filePath(base + QStringLiteral(".framemd5"));
            checks.add(QStringLiteral("framemd5"), QFileInfo(md5).size() > 0, md5);
        }
        if (!audioOnly && before.value(QStringLiteral("QCTOOLSXML_V2_CHOICE")) == QLatin1String("true")) {
            QStringList qc = QDir(logDir).entryList({base + QStringLiteral("*qctools*")}, QDir::Files)
                             + QDir(dir).entryList({base + QStringLiteral("*qctools*")}, QDir::Files);
            checks.add(QStringLiteral("QCTools report"), !qc.isEmpty(), qc.join(QStringLiteral(", ")));
        }
        QJsonArray files;
        for (const QString& folder : QStringList{dir, logDir}) {
            for (const QFileInfo& info : QDir(folder).entryInfoList({base + QStringLiteral("*")}, QDir::Files)) {
                if (info.lastModified() >= started.addSecs(-2)) {
                    files.append(info.absoluteFilePath());
                }
            }
        }
        step->insert(QStringLiteral("files"), files);
    }
    step->insert(QStringLiteral("checks"), checks.list);
    return checks.ok ? 0 : 1;
}

// every video codec x container x audio codec the GUI lets through, recorded
// and verified (the GUI's refusals are listed, not run)
int MainWindow::cliMatrix(double seconds, QJsonObject* step) {
    if (seconds <= 0) {
        seconds = 3;
    }
    const QString baseId = cliValue({QStringLiteral("ID")}).isEmpty() ? QStringLiteral("matrix") : cliValue({QStringLiteral("ID")});
    const QString stamp = QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd-HHmmss"));
    QJsonArray runs;
    int failures = 0;
    int refused = 0;
    int n = 0;
    for (const QString& container : VrecordOptions::containers()) {
        for (const QString& video : VrecordOptions::videoCodecs()) {
            for (const QString& audio : VrecordOptions::audioCodecs()) {
                QJsonObject run{{QStringLiteral("container"), container}, {QStringLiteral("video"), video}, {QStringLiteral("audio"), audio}};
                QString error;
                const bool set = cliApply(QStringLiteral("CONTAINER_CHOICE"), container, &error)
                                 && cliApply(QStringLiteral("VIDEO_CODEC_CHOICE"), video, &error)
                                 && cliApply(QStringLiteral("AUDIO_CODEC_CHOICE"), audio, &error);
                if (!set) {
                    ++refused;
                    run.insert(QStringLiteral("refusedByGui"), error);
                    out(QStringLiteral("  -    %1 / %2 / %3: not offered by the GUI").arg(container, video, audio));
                    runs.append(run);
                    continue;
                }
                cliApply(QStringLiteral("ID"), QStringLiteral("%1_%2_%3").arg(baseId, stamp).arg(++n, 3, 10, QLatin1Char('0')), &error);
                out(QStringLiteral("  run  %1 / %2 / %3").arg(container, video, audio));
                const int result = cliSession(QStringLiteral("record"), seconds, &run);
                run.insert(QStringLiteral("ok"), result == 0);
                failures += result != 0;
                runs.append(run);
            }
        }
    }
    cliApply(QStringLiteral("ID"), baseId, nullptr);
    step->insert(QStringLiteral("runs"), runs);
    step->insert(QStringLiteral("recorded"), n);
    step->insert(QStringLiteral("refusedByGui"), refused);
    step->insert(QStringLiteral("failed"), failures);
    out(QStringLiteral("  matrix: %1 recorded, %2 failed, %3 combinations the GUI does not offer").arg(n).arg(failures).arg(refused));
    return failures == 0 && n > 0 ? 0 : 1;
}

// a plan: {"repeat": N, "set": {KEY: VALUE}, "steps": ["record 5", ["set", "X=Y"], {"cmd": "wait", "args": ["2"]}]}
int MainWindow::cliPlan(const QString& path, QJsonObject* step) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        step->insert(QStringLiteral("error"), QStringLiteral("cannot read %1").arg(path));
        err(QStringLiteral("cannot read %1").arg(path));
        return 1;
    }
    QJsonParseError parseError;
    const QJsonObject plan = QJsonDocument::fromJson(file.readAll(), &parseError).object();
    if (parseError.error != QJsonParseError::NoError) {
        step->insert(QStringLiteral("error"), parseError.errorString());
        err(QStringLiteral("%1: %2").arg(path, parseError.errorString()));
        return 1;
    }
    const QJsonObject sets = plan.value(QStringLiteral("set")).toObject();
    for (auto it = sets.begin(); it != sets.end(); ++it) {
        QString error;
        if (!cliApply(it.key(), it.value().toVariant().toString(), &error)) {
            err(error);
            step->insert(QStringLiteral("error"), error);
            return 1;
        }
    }
    const int repeat = qMax(1, plan.value(QStringLiteral("repeat")).toInt(1));
    const bool stopOnFailure = plan.value(QStringLiteral("stopOnFailure")).toBool(false);
    const QString baseId = cliValue({QStringLiteral("ID")});
    QJsonArray results;
    int failures = 0;
    int stepNumber = 0;
    for (int round = 1; round <= repeat; ++round) {
        if (repeat > 1) {
            out(QStringLiteral("round %1 of %2").arg(round).arg(repeat));
        }
        for (const QJsonValue& entry : plan.value(QStringLiteral("steps")).toArray()) {
            QStringList command;
            if (entry.isString()) {
                command = QProcess::splitCommand(entry.toString());
            } else if (entry.isArray()) {
                for (const QJsonValue& part : entry.toArray()) {
                    command << part.toVariant().toString();
                }
            } else {
                const QJsonObject object = entry.toObject();
                command << object.value(QStringLiteral("cmd")).toString();
                for (const QJsonValue& part : object.value(QStringLiteral("args")).toArray()) {
                    command << part.toVariant().toString();
                }
            }
            QJsonObject result{{QStringLiteral("round"), round}};
            ++stepNumber;
            if (command.value(0) == QLatin1String("record")) {
                // a name of its own: the backend never overwrites a recording
                cliApply(QStringLiteral("ID"), QStringLiteral("%1_r%2_s%3").arg(baseId.isEmpty() ? QStringLiteral("plan") : baseId)
                                                   .arg(round, 3, 10, QLatin1Char('0')).arg(stepNumber, 3, 10, QLatin1Char('0')), nullptr);
            }
            const int code = cliCommand(command, &result);
            failures += code != 0;
            results.append(result);
            if (code != 0 && stopOnFailure) {
                step->insert(QStringLiteral("steps"), results);
                return 1;
            }
        }
    }
    cliApply(QStringLiteral("ID"), baseId, nullptr);
    step->insert(QStringLiteral("steps"), results);
    step->insert(QStringLiteral("failed"), failures);
    return failures == 0 ? 0 : 1;
}

// ---------------------------------------------------------------- commands

namespace {
void printHelp() {
    out(QStringLiteral("VrecordQt6 --cli [options] COMMAND [ARGS]\n"
                       "\n"
                       "The command line drives the same window as the GUI (offscreen).\n"
                       "\n"
                       "Options:\n"
                       "  --config FILE      settings file (default: the GUI's ~/.vrecord.conf)\n"
                       "  --scratch          work on a copy of the settings; nothing is saved back\n"
                       "                     (implied by --test-signal, run and matrix)\n"
                       "  --set KEY=VALUE    a setting, through its GUI control (repeatable)\n"
                       "  --test-signal      sessions record the built-in test signal (no hardware)\n"
                       "  --monitor          show the session monitor (default: none)\n"
                       "  --show             show the window while it runs\n"
                       "  --report FILE      JSON report of every step\n"
                       "  --clean            delete a scratch run's recordings when every step passed\n"
                       "  --verbose          print the activity log as it happens\n"
                       "\n"
                       "Commands (chain several with \";\"):"));
    for (const CommandHelp& command : kCommands) {
        out(QStringLiteral("  %1%2").arg(QString::fromLatin1(command.usage), -30).arg(QString::fromLatin1(command.help)));
    }
}
}  // namespace

int MainWindow::cliCommand(const QStringList& command, QJsonObject* step) {
    const QString name = command.value(0);
    const QStringList args = command.mid(1);
    step->insert(QStringLiteral("command"), command.join(QLatin1Char(' ')));
    out(QStringLiteral("> %1").arg(command.join(QLatin1Char(' '))));
    QElapsedTimer clock;
    clock.start();
    m_cliErrors.clear();
    const auto finish = [&](int result) {
        step->insert(QStringLiteral("ok"), result == 0);
        step->insert(QStringLiteral("seconds"), clock.elapsed() / 1000.0);
        if (!m_cliErrors.isEmpty()) {
            step->insert(QStringLiteral("errors"), QJsonArray::fromStringList(m_cliErrors));
        }
        out(QStringLiteral("  %1 (%2 s)").arg(result == 0 ? QStringLiteral("ok") : QStringLiteral("FAILED")).arg(clock.elapsed() / 1000.0, 0, 'f', 1));
        return result;
    };
    const auto failWith = [&](const QString& message) {
        err(QStringLiteral("  %1").arg(message));
        step->insert(QStringLiteral("error"), message);
        return finish(1);
    };
    const double seconds = args.value(0).toDouble();

    if (name == QLatin1String("help") || name.isEmpty()) {
        printHelp();
        return finish(0);
    }
    if (name == QLatin1String("settings")) {
        QJsonObject values;
        for (const CliSetting& setting : cliSettings()) {
            if (!args.isEmpty() && !args.contains(setting.key)) {
                continue;
            }
            const QString value = cliValue(setting);
            values.insert(setting.key, value);
            QString state = setting.widget && !setting.widget->isEnabled() ? QStringLiteral(" [disabled]") : QString();
            out(QStringLiteral("  %1=%2%3").arg(setting.key, value, state));
            out(QStringLiteral("      %1").arg(cliChoices(setting).join(QStringLiteral(" | "))));
        }
        step->insert(QStringLiteral("settings"), values);
        return finish(0);
    }
    if (name == QLatin1String("get")) {
        for (const CliSetting& setting : cliSettings()) {
            if (setting.key == args.value(0)) {
                const QString value = cliValue(setting);
                out(value);
                step->insert(QStringLiteral("value"), value);
                return finish(0);
            }
        }
        return failWith(QStringLiteral("unknown setting %1").arg(args.value(0)));
    }
    if (name == QLatin1String("set")) {
        for (const QString& pair : args) {
            const int eq = pair.indexOf(QLatin1Char('='));
            QString error;
            if (eq <= 0) {
                return failWith(QStringLiteral("set KEY=VALUE (got \"%1\")").arg(pair));
            }
            if (!cliApply(pair.left(eq), pair.mid(eq + 1), &error)) {
                return failWith(error);
            }
            out(QStringLiteral("  %1=%2").arg(pair.left(eq), cliValue({pair.left(eq)})));
        }
        return finish(0);
    }
    if (name == QLatin1String("save")) {
        saveConfig();
        out(QStringLiteral("  saved %1").arg(QDir::toNativeSeparators(m_config.configPath)));
        return finish(m_cliErrors.isEmpty() ? 0 : 1);
    }
    if (name == QLatin1String("summary")) {
        updateDerivedState();
        out(m_summaryText->toPlainText());
        out(m_validationText->toPlainText());
        step->insert(QStringLiteral("summary"), m_summaryText->toPlainText());
        step->insert(QStringLiteral("validation"), m_validationText->toPlainText());
        return finish(m_validationText->toPlainText().contains(QStringLiteral("ERROR")) ? 1 : 0);
    }
    if (name == QLatin1String("devices")) {
        refreshDeckLinkDevices();
        QJsonArray list;
        for (const DeckLinkDeviceInfo& device : m_devices) {
            out(QStringLiteral("  %1 (%2)%3").arg(device.ffmpegName, device.modelName,
                                                  device.supportsFullDuplex ? QStringLiteral(", full duplex") : QString()));
            // what the card has: the choices the GUI offers for it
            out(QStringLiteral("    video inputs:  %1").arg(DeckLinkDiscovery::connectionNamesFromMask(device.videoInputConnections).join(QStringLiteral(", "))));
            out(QStringLiteral("    video outputs: %1").arg(DeckLinkDiscovery::connectionNamesFromMask(device.videoOutputConnections).join(QStringLiteral(", "))));
            out(QStringLiteral("    audio inputs:  %1").arg(DeckLinkDiscovery::audioInputNamesFromMask(device.audioInputConnections).join(QStringLiteral(", "))));
            out(QStringLiteral("    input modes:   %1").arg(DeckLinkDiscovery::inputModeCodes(device.ffmpegName).join(QLatin1Char(' '))));
            out(QStringLiteral("    input status:  %1").arg(DeckLinkDiscovery::inputStatusText(device.ffmpegName)));
            list.append(device.ffmpegName);
        }
        if (m_devices.isEmpty()) {
            out(QStringLiteral("  no DeckLink devices"));
        }
        step->insert(QStringLiteral("devices"), list);
        return finish(0);
    }
    if (name == QLatin1String("audio-devices")) {
        refreshAudioDevices();
        QJsonArray audio;
        for (int i = 0; i < m_audioDeviceCombo->count(); ++i) {
            out(QStringLiteral("  audio: %1 = %2").arg(m_audioDeviceCombo->itemData(i).toString(), m_audioDeviceCombo->itemText(i)));
            audio.append(m_audioDeviceCombo->itemData(i).toString());
        }
        step->insert(QStringLiteral("audio"), audio);
        return finish(0);
    }
    if (name == QLatin1String("uvc-devices")) {
        refreshUvcDevices();
        QJsonArray video;
        for (int i = 0; i < m_uvcVideoCombo->count(); ++i) {
            out(QStringLiteral("  video: %1 = %2").arg(m_uvcVideoCombo->itemData(i).toString(), m_uvcVideoCombo->itemText(i)));
            video.append(m_uvcVideoCombo->itemData(i).toString());
        }
        for (int i = 0; i < m_uvcAudioCombo->count(); ++i) {
            out(QStringLiteral("  audio: %1 = %2").arg(m_uvcAudioCombo->itemData(i).toString(), m_uvcAudioCombo->itemText(i)));
        }
        for (const Uvc::Mode& mode : m_uvcModes) {
            out(QStringLiteral("  mode: %1 %2 %3-%4 fps").arg(mode.format, mode.size()).arg(mode.minFps).arg(mode.maxFps));
        }
        step->insert(QStringLiteral("video"), video);
        return finish(0);
    }
    if (name == QLatin1String("aja-devices")) {
        refreshAjaDevices();
        QJsonArray cards;
        for (const Aja::Card& card : m_ajaCards) {
            out(QStringLiteral("  %1 = %2%3").arg(card.spec, card.name, card.serial.isEmpty() ? QString() : QStringLiteral(", serial %1").arg(card.serial)));
            out(QStringLiteral("    driver:        %1").arg(card.driver));
            out(QStringLiteral("    video inputs:  %1").arg(Aja::describeInputs(card.inputs)));
            out(QStringLiteral("    audio inputs:  %1").arg(card.audio.join(QStringLiteral(", "))));
            out(QStringLiteral("    channels:      up to %1").arg(card.maxChannels));
            out(QStringLiteral("    capture:       %1").arg(card.canCapture ? QStringLiteral("yes") : QStringLiteral("no")));
            cards.append(card.spec);
        }
        if (m_ajaCards.isEmpty()) {
            out(QStringLiteral("  no AJA cards"));
        }
        step->insert(QStringLiteral("cards"), cards);
        // what the chosen card's input carries now
        syncConfigFromUi();
        if (!m_config.value(QStringLiteral("AJA_DEVICE_CHOICE")).isEmpty()) {
            QString error;
            const QString state = m_backend.detectAjaInput(m_config, &error);
            out(QStringLiteral("  input %1 of %2: %3").arg(m_ajaVideoInputCombo->currentText(), m_ajaCardCombo->currentText(),
                                                          state.isEmpty() ? error : state));
            step->insert(QStringLiteral("input"), state);
        }
        return finish(0);
    }
    if (name == QLatin1String("scope-settings")) {
        // command-line parity for the Scopes tab, its pop-outs and the group window
        static const QStringList panels{QStringLiteral("mini"), QStringLiteral("group1"), QStringLiteral("group2"), QStringLiteral("group3"),
                                        QStringLiteral("group4")};
        static const QStringList layouts{QStringLiteral("single"), QStringLiteral("split"), QStringLiteral("quad")};
        // a group place not yet used starts as the group window makes it
        const auto defaultType = [](const QString& panel) {
            return panel == QStringLiteral("group2") ? Scopes::Type::Vectorscope
                   : panel == QStringLiteral("group3") ? Scopes::Type::RgbParade
                                                       : Scopes::Type::Waveform;
        };
        bool onOff = false;
        const auto parseOnOff = [&onOff](const QString& v) {
            const QString value = v.trimmed().toLower();
            onOff = value == QStringLiteral("on") || value == QStringLiteral("1") || value == QStringLiteral("open") || value == QStringLiteral("true");
            return onOff || value == QStringLiteral("off") || value == QStringLiteral("0") || value == QStringLiteral("closed")
                   || value == QStringLiteral("false");
        };
        for (const QString& pair : args) {
            const int eq = pair.indexOf(QLatin1Char('='));
            if (eq <= 0) {
                return failWith(QStringLiteral("NAME=VALUE (got \"%1\")").arg(pair));
            }
            const QString key = pair.left(eq).trimmed();
            const QString value = pair.mid(eq + 1).trimmed();
            if (key == QStringLiteral("enabled")) {
                if (!parseOnOff(value)) {
                    return failWith(QStringLiteral("enabled: on or off"));
                }
                m_scopeDock->setScopesEnabled(onOff);
            } else if (key == QStringLiteral("group")) {
                if (!parseOnOff(value)) {
                    return failWith(QStringLiteral("group: open or closed"));
                }
                onOff ? m_scopeDock->openGroupWindow() : m_scopeDock->closeGroupWindow();
            } else if (key == QStringLiteral("group.layout")) {
                const int mode = layouts.indexOf(value.toLower());
                if (mode < 0) {
                    return failWith(QStringLiteral("group.layout: single / split / quad"));
                }
                QSettings().setValue(QStringLiteral("scopes/group/layout"), mode);
                if (m_scopeDock->groupWindow()) {
                    m_scopeDock->groupWindow()->setLayoutMode(mode);
                }
            } else {
                const int dot = key.indexOf(QLatin1Char('.'));
                const QString panel = key.left(dot);
                const QString setting = key.mid(dot + 1);
                if (dot <= 0 || !panels.contains(panel)) {
                    return failWith(QStringLiteral("no scope setting \"%1\" (PANEL.SETTING, PANEL = %2)").arg(key, panels.join(QStringLiteral(", "))));
                }
                ScopeSlotHost* host = m_scopeDock->host(panel);
                if (setting == QStringLiteral("popped")) {
                    if (!host) {
                        return failWith(QStringLiteral("%1 is in the group window: open it first (group=open)").arg(panel));
                    }
                    if (!parseOnOff(value)) {
                        return failWith(QStringLiteral("%1.popped: on or off").arg(panel));
                    }
                    onOff ? host->popOut() : host->restore();
                    continue;
                }
                Scopes::Settings settings;
                if (host) {
                    settings = host->scopeSlot()->settings();
                } else {
                    settings.type = defaultType(panel);
                    settings.load(QStringLiteral("scopes/%1").arg(panel));
                }
                QString error;
                if (!settings.set(setting, value, &error)) {
                    return failWith(QStringLiteral("%1: %2").arg(panel, error));
                }
                if (host) {
                    host->scopeSlot()->applySettings(settings);
                } else {
                    settings.save(QStringLiteral("scopes/%1").arg(panel));
                }
            }
        }
        QStringList lines;
        lines << QStringLiteral("enabled=%1  (on / off)").arg(m_scopeDock->scopesEnabled() ? QStringLiteral("on") : QStringLiteral("off"))
              << QStringLiteral("group=%1  (open / closed)").arg(m_scopeDock->groupWindow() ? QStringLiteral("open") : QStringLiteral("closed"))
              << QStringLiteral("group.layout=%1  (single / split / quad)")
                     .arg(layouts.value(QSettings().value(QStringLiteral("scopes/group/layout"), 2).toInt()));
        for (const QString& panel : panels) {
            ScopeSlotHost* host = m_scopeDock->host(panel);
            Scopes::Settings settings;
            if (host) {
                settings = host->scopeSlot()->settings();
                lines << QStringLiteral("%1.popped=%2  (on / off)").arg(panel, host->isPoppedOut() ? QStringLiteral("on") : QStringLiteral("off"));
            } else {
                settings.type = defaultType(panel);
                settings.load(QStringLiteral("scopes/%1").arg(panel));
            }
            for (const QString& line : settings.describe()) {
                lines << QStringLiteral("%1.%2").arg(panel, line);
            }
        }
        for (const QString& line : lines) {
            out(QStringLiteral("  %1").arg(line));
        }
        step->insert(QStringLiteral("settings"), QJsonArray::fromStringList(lines));
        return finish(0);
    }
    if (name == QLatin1String("uvc-controls") || name == QLatin1String("uvc-reset")) {
        if (!m_uvcListed) {
            refreshUvcDevices();
        }
        if (name == QLatin1String("uvc-reset")) {
            m_uvcControls->resetToDefaults();
            return finish(0);
        }
        for (const QString& pair : args) {
            const int eq = pair.indexOf(QLatin1Char('='));
            QString error;
            if (eq <= 0 || !m_uvcControls->setControlByName(pair.left(eq), pair.mid(eq + 1), &error)) {
                return failWith(eq <= 0 ? QStringLiteral("NAME=VALUE (got \"%1\")").arg(pair) : error);
            }
        }
        const QStringList lines = m_uvcControls->describeControls();
        for (const QString& line : lines) {
            out(QStringLiteral("  %1").arg(line));
        }
        if (lines.isEmpty()) {
            out(QStringLiteral("  no UVC device controls (select a device: set UVC_VIDEO_DEVICE=...)"));
        }
        step->insert(QStringLiteral("controls"), QJsonArray::fromStringList(lines));
        return finish(0);
    }
    if (name == QLatin1String("record") || name == QLatin1String("passthrough") || name == QLatin1String("audio-check")) {
        return finish(cliSession(name, seconds, step));
    }
    if (name == QLatin1String("matrix")) {
        return finish(cliMatrix(seconds, step));
    }
    if (name == QLatin1String("run")) {
        if (m_cliDepth > 4) {
            return failWith(QStringLiteral("plans nest too deep"));
        }
        ++m_cliDepth;
        const int result = cliPlan(args.value(0), step);
        --m_cliDepth;
        return finish(result);
    }
    if (name == QLatin1String("wait")) {
        cliWait(seconds);
        return finish(0);
    }
    if (name == QLatin1String("scopes")) {
        if (seconds <= 0) {
            return failWith(QStringLiteral("scopes SECONDS"));
        }
        // the preview with the feed (Scopes on), for SECONDS
        if (!m_scopeDock->scopesEnabled()) {
            m_scopeDock->setScopesEnabled(true);   // restarts a running preview with the feed
        }
        const bool started = !m_backend.isVideoPreviewActive();
        if (started) {
            togglePreview();
        }
        const quint64 before = m_scopeHub->framesReceived();
        cliWait(seconds);
        const quint64 received = m_scopeHub->framesReceived() - before;
        Scopes::Frame frame;
        const bool haveFrame = m_scopeHub->currentFrame(&frame) && frame.isValid();
        if (started && m_backend.isVideoPreviewActive()) {
            togglePreview();
        }
        // the frame's levels as received (10-bit codes): hard data next to the images
        QString levels = QStringLiteral("no frame");
        if (haveFrame) {
            const auto range = [](const std::vector<uint16_t>& plane) {
                const auto [lo, hi] = std::minmax_element(plane.cbegin(), plane.cend());
                double sum = 0.0;
                for (const uint16_t v : plane) {
                    sum += v;
                }
                return QStringLiteral("%1-%2 (mean %3)").arg(*lo).arg(*hi).arg(sum / std::max<size_t>(1, plane.size()), 0, 'f', 1);
            };
            levels = QStringLiteral("%1x%2, %3 lines; Y %4, Cb %5, Cr %6")
                         .arg(frame.width).arg(frame.height).arg(frame.lines)
                         .arg(range(frame.y), range(frame.cb), range(frame.cr));
        }
        // one image of each scope (default settings) in the recording folder
        QStringList saved;
        const QString dir = m_config.value(QStringLiteral("DIR"));
        for (int i = 0; i < Scopes::kTypeCount && haveFrame; ++i) {
            Scopes::Settings settings;
            settings.type = Scopes::Type(i);
            settings.palette = palette();
            const QSize size = settings.type == Scopes::Type::Vectorscope ? QSize(720, 720) : QSize(960, 540);
            const QString path = QDir(dir).filePath(QStringLiteral("scope-%1.png").arg(Scopes::typeKey(settings.type)));
            if (Scopes::render(frame, settings, size).save(path)) {
                saved << QDir::toNativeSeparators(path);
                out(QStringLiteral("  %1").arg(QDir::toNativeSeparators(path)));
            }
        }
        Checks checks;
        checks.add(QStringLiteral("scope frames"), received > 0, QStringLiteral("%1 frames - %2").arg(received).arg(levels));
        checks.add(QStringLiteral("scope images"), saved.size() == Scopes::kTypeCount, QStringLiteral("%1 saved").arg(saved.size()));
        step->insert(QStringLiteral("frames"), qint64(received));
        step->insert(QStringLiteral("levels"), levels);
        step->insert(QStringLiteral("images"), QJsonArray::fromStringList(saved));
        step->insert(QStringLiteral("checks"), checks.list);
        return finish(checks.ok ? 0 : 1);
    }
    if (name == QLatin1String("preview")) {
        if (seconds <= 0) {
            return failWith(QStringLiteral("preview SECONDS"));
        }
        int frames = 0;
        QString mode;
        QString lastStatus;   // why there were none: the window's "Input preview ..." line
        const auto counted = connect(&m_backend, &BackendController::inputFrame, this, [&frames](const QImage&) { ++frames; });
        const auto modes = connect(&m_backend, &BackendController::inputModeDetected, this, [&mode](const QString& code) { mode = code; });
        const auto statuses = connect(&m_backend, &BackendController::inputStatus, this, [&lastStatus](const QString& text) { lastStatus = text; });
        if (!m_backend.isVideoPreviewActive()) {
            togglePreview();
        }
        cliWait(seconds);
        if (m_backend.isVideoPreviewActive()) {
            togglePreview();
        }
        disconnect(counted);
        disconnect(modes);
        disconnect(statuses);
        Checks checks;
        checks.add(QStringLiteral("preview frames"), frames > 0,
                   QStringLiteral("%1 frames%2%3")
                       .arg(frames)
                       .arg(mode.isEmpty() ? QString() : QStringLiteral(", input %1").arg(mode))
                       .arg(frames > 0 || lastStatus.isEmpty() ? QString() : QStringLiteral(" - input preview %1").arg(lastStatus)));
        if (frames == 0 && !lastStatus.isEmpty()) {
            step->insert(QStringLiteral("status"), lastStatus);
        }
        checks.add(QStringLiteral("input signal"), !m_inputSignalMissing,
                   m_inputSignalMissing ? QStringLiteral("the card reports no signal on its input") : QStringLiteral("no loss reported"));
        step->insert(QStringLiteral("frames"), frames);
        step->insert(QStringLiteral("checks"), checks.list);
        return finish(checks.ok ? 0 : 1);
    }
    if (name == QLatin1String("play-file")) {
        QString error;
        if (!args.value(0).isEmpty() && args.value(0).toDouble() == 0 && !cliApply(QStringLiteral("VRECORD_PLAY_FILE"), args.value(0), &error)) {
            return failWith(error);
        }
        const double playSeconds = args.value(0).toDouble() > 0 ? args.value(0).toDouble() : args.value(1).toDouble();
        int frames = 0;
        const auto counted = connect(&m_backend, &BackendController::outputFrame, this, [&frames](const QImage&) { ++frames; });
        startFileOutput();
        if (playSeconds > 0) {
            cliWait(playSeconds);
        } else {
            cliWait(10, [this] { return m_backend.isFileOutputActive(); });
        }
        Checks checks;
        checks.add(QStringLiteral("playout running"), m_backend.isFileOutputActive() || frames > 0,
                   QStringLiteral("%1 frames shown%2").arg(frames).arg(m_cliErrors.isEmpty() ? QString() : QStringLiteral("; ") + m_cliErrors.join(QStringLiteral("; "))));
        if (playSeconds > 0) {
            stopAllOutputs();
        }
        disconnect(counted);
        step->insert(QStringLiteral("checks"), checks.list);
        return finish(checks.ok ? 0 : 1);
    }
    if (name == QLatin1String("pause")) {
        togglePlayPause();
        return finish(m_cliErrors.isEmpty() ? 0 : 1);
    }
    if (name == QLatin1String("step")) {
        bool ok = false;
        const int frames = args.value(0).toInt(&ok);
        if (!ok) {
            return failWith(QStringLiteral("step FRAMES"));
        }
        stepPlayback(frames);
        return finish(m_cliErrors.isEmpty() ? 0 : 1);
    }
    if (name == QLatin1String("seek")) {
        m_timecodeEdit->setText(args.value(0));
        seekToTimecodeEdit();
        return finish(m_cliErrors.isEmpty() ? 0 : 1);
    }
    if (name == QLatin1String("stop-output")) {
        stopAllOutputs();
        return finish(m_cliErrors.isEmpty() ? 0 : 1);
    }
    if (name == QLatin1String("test-signal")) {
        bool ok = false;
        const bool on = parseBool(args.value(0), &ok);
        if (!ok) {
            return failWith(QStringLiteral("test-signal on|off"));
        }
        if (m_testSignalOutputCheck->isChecked() != on) {
            m_testSignalOutputCheck->click();
        }
        cliWait(2);
        Checks checks;
        checks.add(QStringLiteral("test signal %1").arg(on ? QStringLiteral("running") : QStringLiteral("stopped")),
                   m_backend.isManagedTestSignalRunning() == on && m_cliErrors.isEmpty(), m_cliErrors.join(QStringLiteral("; ")));
        step->insert(QStringLiteral("checks"), checks.list);
        return finish(checks.ok ? 0 : 1);
    }
    if (name == QLatin1String("apply-connector")) {
        const qsizetype before = m_activityText ? m_activityText->toPlainText().size() : 0;
        applyVideoOutputConnection();
        // what the card now has on (Auto: the connector for the output standard)
        if (m_activityText) {
            const QStringList lines = m_activityText->toPlainText().mid(before).split(QLatin1Char('\n'), Qt::SkipEmptyParts);
            for (const QString& line : lines) {
                if (line.contains(QStringLiteral("Video output connector"))) {
                    out(QStringLiteral("  %1").arg(line));
                    step->insert(QStringLiteral("connector"), line);
                }
            }
        }
        return finish(m_cliErrors.isEmpty() ? 0 : 1);
    }
    if (name == QLatin1String("deck")) {
        if (!m_deckControl->isAvailable()) {
            return failWith(QStringLiteral("deckcontrol is not installed"));
        }
        if (!m_deckControlToggle->isChecked()) {
            m_deckControlToggle->click();
        }
        QString reply;
        bool done = false;
        const auto replied = connect(m_deckControl, &DeckControl::commandFinished, this, [&](const QString&, const QString& message) {
            reply = message;
            done = true;
        });
        m_deckControl->command(args.value(0), args.value(1));
        cliWait(15, [&done] { return done; });
        disconnect(replied);
        out(QStringLiteral("  %1").arg(reply));
        step->insert(QStringLiteral("reply"), reply);
        return done ? finish(0) : failWith(QStringLiteral("deck did not answer"));
    }
    if (name == QLatin1String("timecode-scan")) {
        startTimecodeScan();
        cliWait(120, [this] { return m_timecodeScanButton->isEnabled(); });
        out(m_timecodeScanText->toPlainText());
        step->insert(QStringLiteral("result"), m_timecodeScanText->toPlainText());
        return finish(m_cliErrors.isEmpty() ? 0 : 1);
    }
    if (name == QLatin1String("components")) {
        const QVector<ComponentStatus> components = checkComponents(m_backend.packageRoot());
        showComponents(components);
        bool requiredOk = true;
        QJsonArray list;
        for (const ComponentStatus& c : components) {
            out(QStringLiteral("  %1 %2 %3 %4").arg(c.found ? (c.degraded ? QStringLiteral("~ ") : QStringLiteral("ok")) : QStringLiteral("--"),
                                                    c.name, c.version, c.detail));
            requiredOk = requiredOk && (c.found || !c.required);
            list.append(QJsonObject{{QStringLiteral("name"), c.name}, {QStringLiteral("found"), c.found},
                                    {QStringLiteral("degraded"), c.degraded}, {QStringLiteral("version"), c.version}});
        }
        step->insert(QStringLiteral("components"), list);
        return finish(requiredOk ? 0 : 1);
    }
    if (name == QLatin1String("update-check")) {
        bool done = false;
        QString message;
        const auto checked = connect(m_updates, &UpdateManager::checkFinished, this,
                                     [&](bool ok, bool available, const UpdateInfo& info, const QString& text) {
            message = QStringLiteral("ok=%1 available=%2 %3 %4").arg(int(ok)).arg(int(available)).arg(info.tag, text);
            done = true;
        });
        m_updates->check(true);
        cliWait(120, [&done] { return done; });
        disconnect(checked);
        out(QStringLiteral("  %1").arg(message));
        step->insert(QStringLiteral("result"), message);
        return done ? finish(0) : failWith(QStringLiteral("no answer"));
    }
    if (name == QLatin1String("update-install")) {
        installUpdateNow();
        return finish(m_cliErrors.isEmpty() ? 0 : 1);
    }
    if (name == QLatin1String("parity")) {
        const QStringList problems = cliParityProblems();
        for (const QString& problem : problems) {
            out(QStringLiteral("  %1").arg(problem));
        }
        step->insert(QStringLiteral("problems"), QJsonArray::fromStringList(problems));
        return finish(problems.isEmpty() ? 0 : 1);
    }
    return failWith(QStringLiteral("unknown command %1 (\"help\" lists them)").arg(name));
}

int MainWindow::runCli(const QStringList& command, const CliOptions& options) {
    m_cli = options;
    QJsonArray steps;
    int failures = 0;
    const auto record = [&](const QStringList& line) {
        QJsonObject step;
        failures += cliCommand(line, &step) != 0;
        steps.append(step);
    };
    // the input: the test signal comes in place of the DeckLink input
    QStringList setup;
    if (options.testSignal) {
        setup << QStringLiteral("DEVICE_INPUT_CHOICE=0");
    }
    setup << options.sets;
    if (!setup.isEmpty()) {
        record(QStringList{QStringLiteral("set")} + setup);
    }
    // a scratch run records into a folder of its own, never the user's
    // recording folder, unless --set DIR=... names one
    const auto setsKey = [&options](const QString& key) {
        return std::any_of(options.sets.cbegin(), options.sets.cend(),
                           [&key](const QString& pair) { return pair.startsWith(key + QLatin1Char('=')); });
    };
    QString runFolder;
    if (options.scratch && !setsKey(QStringLiteral("DIR"))) {
        const QString dir = QDir(Platform::stateDir(m_backend.packageRoot()))
                                .filePath(QStringLiteral("cli-output/%1").arg(QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd-HHmmss-zzz"))));
        QDir().mkpath(dir);
        QString ignored;
        cliApply(QStringLiteral("DIR"), dir, &ignored);
        out(QStringLiteral("recording folder: %1").arg(QDir::toNativeSeparators(dir)));
        runFolder = dir;
    }
    if (options.scratch && !setsKey(QStringLiteral("LOGDIR"))) {
        QString ignored;
        cliApply(QStringLiteral("LOGDIR"), m_config.value(QStringLiteral("DIR")), &ignored);
    }
    if (failures == 0) {
        // "a ; b ; c": several commands in one window
        QStringList current;
        for (const QString& word : command) {
            if (word == QLatin1String(";")) {
                if (!current.isEmpty()) {
                    record(current);
                }
                current.clear();
            } else {
                current << word;
            }
        }
        if (!current.isEmpty() || command.isEmpty()) {
            record(current);
        }
    }
    if (!options.reportPath.isEmpty()) {
        QFile file(options.reportPath);
        if (file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            const QJsonObject report{
                {QStringLiteral("vrecord"), QCoreApplication::applicationVersion()},
                {QStringLiteral("started"), QDateTime::currentDateTime().toString(Qt::ISODate)},
                {QStringLiteral("config"), m_config.configPath},
                {QStringLiteral("testSignal"), options.testSignal},
                {QStringLiteral("steps"), steps},
                {QStringLiteral("failed"), failures},
                {QStringLiteral("ok"), failures == 0},
            };
            file.write(QJsonDocument(report).toJson());
            out(QStringLiteral("report: %1").arg(QDir::toNativeSeparators(options.reportPath)));
        } else {
            err(QStringLiteral("cannot write the report %1").arg(options.reportPath));
            ++failures;
        }
    }
    // --clean: a passing run's recordings go (a failing run keeps them to look at)
    if (options.clean && failures == 0 && !runFolder.isEmpty()) {
        QDir(runFolder).removeRecursively();
        QDir().rmdir(QFileInfo(runFolder).absolutePath());   // cli-output itself, once empty
        out(QStringLiteral("removed %1").arg(QDir::toNativeSeparators(runFolder)));
    } else if (!runFolder.isEmpty() && QDir().rmdir(runFolder)) {
        QDir().rmdir(QFileInfo(runFolder).absolutePath());   // a run that wrote nothing leaves no folder
    }
    out(failures == 0 ? QStringLiteral("PASS") : QStringLiteral("FAIL: %1 step(s) failed").arg(failures));
    return failures == 0 ? 0 : 1;
}
