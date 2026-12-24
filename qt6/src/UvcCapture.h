#pragma once

// Generic UVC / OS capture devices (USB capture sticks, webcams, Elgato,
// AVerMedia ...) as a vrecord input: DEVICE_INPUT_CHOICE 3.
//
// ffmpeg reaches them through the system's capture API:
//   Windows  DirectShow     -f dshow -i "video=<name>:audio=<name>"
//   Linux    V4L2 (+ ALSA)  -f v4l2 -i /dev/videoN [-f alsa -i hw:CARD=..]
//   macOS    AVFoundation   -f avfoundation -i "<video name>:<audio name>"
//
// Pure functions (no processes): the device / mode lists are parsed from
// ffmpeg's own listings, and the input arguments are built from the config,
// so the self-test can check all three systems on any one of them. The
// vrecord script builds the same input for its recordings (_uvc_grab_input).
//
// Config keys:
//   UVC_VIDEO_DEVICE / UVC_VIDEO_DEVICE_NAME   what -i gets / what the user sees
//   UVC_AUDIO_DEVICE / UVC_AUDIO_DEVICE_NAME   empty = no audio device (silence)
//   UVC_FORMAT_CHOICE   Auto | mjpeg | h264 | yuyv422 | nv12 ...
//   UVC_SIZE_CHOICE     Auto | <W>x<H>
//   UVC_FPS_CHOICE      Auto | 59.94 | 50 | ...
//   UVC_SCAN_CHOICE     Progressive | Interlaced (top field first) | Interlaced (bottom field first)
//   UVC_RECORD_CHOICE   Encode | Stream copy
//
// macOS also lists the I-O DATA GV-USB2 itself (id gvusb2:video): no driver
// claims it there, so gvusb2-capture (GV-USB2-Universal) drives it over USB
// and hands ffmpeg one live Matroska stream (see "GV-USB2, direct" below).

#include <QByteArray>
#include <QList>
#include <QRegularExpression>
#include <QString>
#include <QStringList>

#include <algorithm>
#include <cmath>

namespace Uvc {

enum class Api { DShow, V4l2, AvFoundation };

inline Api currentApi() {
#if defined(Q_OS_WIN)
    return Api::DShow;
#elif defined(Q_OS_MACOS)
    return Api::AvFoundation;
#else
    return Api::V4l2;
#endif
}

inline QString apiName(Api api) {
    switch (api) {
    case Api::DShow: return QStringLiteral("DirectShow");
    case Api::AvFoundation: return QStringLiteral("AVFoundation");
    case Api::V4l2: break;
    }
    return QStringLiteral("V4L2");
}

struct Device {
    QString name;   // shown to the user
    QString id;     // what the capture API opens
};

struct Mode {
    QString format;      // mjpeg, h264, yuyv422 ... (empty: the API does not say)
    int width = 0;
    int height = 0;
    double minFps = 0;   // 0 / 0: the API lists no rates for it
    double maxFps = 0;
    QString size() const { return QStringLiteral("%1x%2").arg(width).arg(height); }
};

inline const QString kAuto = QStringLiteral("Auto");

inline QStringList scanChoices() {
    return {QStringLiteral("Progressive"), QStringLiteral("Interlaced (top field first)"), QStringLiteral("Interlaced (bottom field first)")};
}
inline QStringList recordChoices() {
    return {QStringLiteral("Encode"), QStringLiteral("Stream copy")};
}
// idet's per-frame line "lavfi.idet.single.current_frame=<verdict>": 't',
// 'b', 'p', or 0 (undetermined, or another line)
inline char idetVerdict(const QByteArray& line) {
    static const QByteArray prefix("lavfi.idet.single.current_frame=");
    if (!line.startsWith(prefix)) {
        return 0;
    }
    const QByteArray verdict = line.mid(prefix.size()).trimmed();
    return verdict == "tff" ? 't' : verdict == "bff" ? 'b' : verdict == "progressive" ? 'p' : 0;
}

// the field order the votes show ("tff" / "bff" / "prog"): at least 60
// determined frames and 85 % of them alike; else empty (a still picture
// decides nothing)
inline QString fieldOrderFromVotes(const QByteArray& votes, QString* detail = nullptr) {
    const qsizetype total = votes.size();
    const qsizetype tff = votes.count('t');
    const qsizetype bff = votes.count('b');
    const qsizetype prog = votes.count('p');
    if (detail) {
        *detail = QStringLiteral("%1 frames: TFF %2, BFF %3, progressive %4").arg(total).arg(tff).arg(bff).arg(prog);
    }
    if (total < 60) {
        return QString();
    }
    if (tff * 100 >= total * 85) {
        return QStringLiteral("tff");
    }
    if (bff * 100 >= total * 85) {
        return QStringLiteral("bff");
    }
    if (prog * 100 >= total * 85) {
        return QStringLiteral("prog");
    }
    return QString();
}

// DirectShow lists codecs (vcodec=) apart from pixel formats: the packed
// 10-bit / RGB ones (v210, r210 ...) are codecs too
inline bool isDshowCodec(const QString& format) {
    static const QStringList codecs{QStringLiteral("mjpeg"), QStringLiteral("h264"), QStringLiteral("hevc"),
                                    QStringLiteral("v210"), QStringLiteral("r210"), QStringLiteral("v410"),
                                    QStringLiteral("dvvideo"), QStringLiteral("mpeg2video")};
    return codecs.contains(format);
}

// ---- device listings

// ffmpeg -list_devices true -f dshow -i dummy
//   [in#0 @ 0x..] "USB Video" (video)
//   [in#0 @ 0x..] "Digital Audio Interface (USB Digital Audio)" (audio)
//   [in#0 @ 0x..] "Blackmagic WDM Capture" (audio, video)
inline void parseDshowDevices(const QString& text, QList<Device>* video, QList<Device>* audio) {
    static const QRegularExpression line(QStringLiteral("\"([^\"]+)\"\\s+\\(([a-z, ]+)\\)"));
    for (const QString& raw : text.split(QLatin1Char('\n'))) {
        const auto match = line.match(raw);
        if (!match.hasMatch()) {
            continue;
        }
        const Device device{match.captured(1), match.captured(1)};
        const QString kinds = match.captured(2);
        if (kinds.contains(QStringLiteral("video")) && video) {
            video->append(device);
        }
        if (kinds.contains(QStringLiteral("audio")) && audio) {
            audio->append(device);
        }
    }
}

// ffmpeg -sources v4l2 / -sources alsa
//   Auto-detected sources for v4l2:
//     /dev/video0 [USB Video: USB Video]
//   * hw:CARD=MS2109,DEV=0 [MS2109, USB Audio]
// newer ffmpeg adds the media types after the name: "/dev/video2 [GV-USB2] (none)"
inline QList<Device> parseSources(const QString& text) {
    static const QRegularExpression line(QStringLiteral("^\\s*\\*?\\s*(\\S+)\\s+\\[(.*)\\](?:\\s+\\([^()]*\\))?\\s*$"));
    QList<Device> devices;
    for (const QString& raw : text.split(QLatin1Char('\n'))) {
        const auto match = line.match(raw.trimmed().isEmpty() ? QString() : raw);
        if (!match.hasMatch() || match.captured(1).endsWith(QLatin1Char(':'))) {
            continue;
        }
        const QString id = match.captured(1);
        devices.append({QStringLiteral("%1 (%2)").arg(match.captured(2).trimmed(), id), id});
    }
    return devices;
}

// ffmpeg -f avfoundation -list_devices true -i ""
//   [AVFoundation indev @ 0x..] AVFoundation video devices:
//   [AVFoundation indev @ 0x..] [0] USB Video
//   [AVFoundation indev @ 0x..] [1] Capture screen 0
//   [AVFoundation indev @ 0x..] AVFoundation audio devices:
//   [AVFoundation indev @ 0x..] [0] USB Digital Audio
inline void parseAvfDevices(const QString& text, QList<Device>* video, QList<Device>* audio) {
    static const QRegularExpression entry(QStringLiteral("\\[(\\d+)\\] (.+)$"));
    QList<Device>* into = nullptr;
    for (const QString& raw : text.split(QLatin1Char('\n'))) {
        if (raw.contains(QStringLiteral("AVFoundation video devices"))) {
            into = video;
            continue;
        }
        if (raw.contains(QStringLiteral("AVFoundation audio devices"))) {
            into = audio;
            continue;
        }
        const auto match = entry.match(raw.trimmed());
        if (!into || !match.hasMatch()) {
            continue;
        }
        const QString name = match.captured(2).trimmed();
        if (name.startsWith(QStringLiteral("Capture screen"))) {
            continue;   // a screen grab is not a capture card
        }
        into->append({name, name});
    }
}

// the audio device that belongs to a video device, by the names the system
// lists (choosing the video then picks it): the same name (a device listed
// for both, e.g. "Blackmagic WDM Capture"); "<name> Audio", with an input
// word at the end of the video name dropped first ("GV-USB2", and the older
// driver's "GV-USB2 Composite" / "GV-USB2 S-Video" -> "GV-USB2 Audio"); or
// the Windows endpoint form "<kind> (<video name>)".
// Empty: none recognised (the audio choice is left as it is).
inline QString pairedAudioDevice(const QString& video, const QList<Device>& audio) {
    if (video.trimmed().isEmpty()) {
        return QString();
    }
    for (const Device& device : audio) {
        if (device.name == video) {
            return device.id;
        }
    }
    static const QRegularExpression inputWord(QStringLiteral("\\s+(?:Composite|S-?Video|Component|HDMI|SDI|Capture)\\s*$"),
                                              QRegularExpression::CaseInsensitiveOption);
    QString base = video;
    base.remove(inputWord);
    base = base.trimmed();
    for (const Device& device : audio) {
        if (device.name.compare(base + QStringLiteral(" Audio"), Qt::CaseInsensitive) == 0) {
            return device.id;
        }
    }
    for (const Device& device : audio) {
        if (device.name.endsWith(QStringLiteral("(%1)").arg(video), Qt::CaseInsensitive)) {
            return device.id;
        }
    }
    return QString();
}

// the program capturing from the device now, for the message when an open
// fails because the device is busy. Windows, GV-USB2: our DirectShow driver
// serves one program at a time, and a second one gets only "I/O error" from
// ffmpeg; the capturing process publishes its status (with its PID) every
// 200 ms, so the holder can be named: "ffmpeg-ma.exe (PID 52848), started
// by VrecordQt6.exe (PID 22740)". Empty when no other capture is known (and
// on other systems). Defined in UvcControls.cpp (it reads the registry).
QString deviceHolder(const QString& device);

// ALSA lists every PCM alias (front:, surround51:, dmix, iec958 ...): keep
// the ones a capture opens - the default device, the cards' hw / plughw
// devices, and the PulseAudio / PipeWire bridges
inline QList<Device> captureAlsaDevices(const QList<Device>& all) {
    QList<Device> kept;
    for (const Device& device : all) {
        const QString& id = device.id;
        if (id == QStringLiteral("default") || id == QStringLiteral("pulse") || id == QStringLiteral("pipewire")
            || id.startsWith(QStringLiteral("hw:")) || id.startsWith(QStringLiteral("plughw:"))) {
            kept << device;
        }
    }
    return kept;
}

// ---- mode listings

// ffmpeg -f dshow -list_options true -i video="<name>"
//   vcodec=mjpeg  min s=1920x1080 fps=5 max s=1920x1080 fps=60.0002
//   pixel_format=yuyv422  min s=720x480 fps=29.97 max s=720x480 fps=29.97
inline QList<Mode> parseDshowModes(const QString& text) {
    static const QRegularExpression line(QStringLiteral(
        "(vcodec|pixel_format)=(\\S+)\\s+min s=(\\d+)x(\\d+) fps=([\\d.]+)\\s+max s=(\\d+)x(\\d+) fps=([\\d.]+)"));
    QList<Mode> modes;
    for (const QString& raw : text.split(QLatin1Char('\n'))) {
        const auto match = line.match(raw);
        if (!match.hasMatch()) {
            continue;
        }
        Mode mode;
        mode.format = match.captured(2);
        mode.width = match.captured(6).toInt();
        mode.height = match.captured(7).toInt();
        mode.minFps = match.captured(5).toDouble();
        mode.maxFps = match.captured(8).toDouble();
        modes.append(mode);
    }
    return modes;
}

// ffmpeg -f v4l2 -list_formats all -i /dev/videoN
//   [video4linux2,v4l2 @ 0x..] Raw       :     yuyv422 :           YUYV 4:2:2 : 640x480 1280x720 1920x1080
//   [video4linux2,v4l2 @ 0x..] Compressed:       mjpeg :          Motion-JPEG : 640x480 1920x1080
inline QList<Mode> parseV4l2Modes(const QString& text) {
    static const QRegularExpression line(QStringLiteral("(Raw|Compressed)\\s*:\\s*(\\S+)\\s*:[^:]*:\\s*(.*)$"));
    static const QRegularExpression size(QStringLiteral("^(\\d+)x(\\d+)$"));
    QList<Mode> modes;
    for (const QString& raw : text.split(QLatin1Char('\n'))) {
        const auto match = line.match(raw.trimmed());
        if (!match.hasMatch()) {
            continue;
        }
        for (const QString& token : match.captured(3).split(QLatin1Char(' '), Qt::SkipEmptyParts)) {
            const auto sizeMatch = size.match(token);
            if (sizeMatch.hasMatch()) {
                Mode mode;
                mode.format = match.captured(2);
                mode.width = sizeMatch.captured(1).toInt();
                mode.height = sizeMatch.captured(2).toInt();
                modes.append(mode);
            }
        }
    }
    return modes;
}

// ffmpeg -f avfoundation -framerate 1 -i "<name>" (refused; it then lists)
//   [avfoundation @ 0x..] Supported modes:
//   [avfoundation @ 0x..]   1920x1080@[60.000000 60.000000]fps
inline QList<Mode> parseAvfModes(const QString& text) {
    static const QRegularExpression line(QStringLiteral("(\\d+)x(\\d+)@\\[([\\d.]+) ([\\d.]+)\\]fps"));
    QList<Mode> modes;
    for (const QString& raw : text.split(QLatin1Char('\n'))) {
        const auto match = line.match(raw);
        if (!match.hasMatch()) {
            continue;
        }
        Mode mode;
        mode.width = match.captured(1).toInt();
        mode.height = match.captured(2).toInt();
        mode.minFps = match.captured(3).toDouble();
        mode.maxFps = match.captured(4).toDouble();
        modes.append(mode);
    }
    return modes;
}

// ffmpeg -f avfoundation -pixel_format <unsupported> ... (it lists, then
// carries on with the first one)
//   [avfoundation @ 0x..] Selected pixel format (yuv420p10le) is not supported by the input device.
//   [avfoundation @ 0x..] Supported pixel formats:
//   [avfoundation @ 0x..]   uyvy422
//   [avfoundation @ 0x..]   yuyv422
//   [avfoundation @ 0x..] Overriding selected pixel format to use uyvy422 instead.
inline QStringList parseAvfPixelFormats(const QString& text) {
    static const QRegularExpression entry(QStringLiteral("^(?:\\[[^\\]]*\\])?\\s+([a-z0-9_]+)\\s*$"));
    QStringList formats;
    bool inList = false;
    for (const QString& raw : text.split(QLatin1Char('\n'))) {
        if (raw.contains(QStringLiteral("Supported pixel formats"))) {
            inList = true;
            continue;
        }
        if (!inList) {
            continue;
        }
        const auto match = entry.match(raw);
        if (!match.hasMatch()) {
            break;
        }
        if (!formats.contains(match.captured(1))) {
            formats << match.captured(1);
        }
    }
    return formats;
}

// ---- choices offered for a mode list

// AVFoundation has no usable default: without -framerate it asks for 29.97
// (refused by a 25 / 50 / 60 device) and without -video_size for no size, so
// once the device's modes are known its size and rate are always chosen
inline bool isGvusb2Direct(const QString& id);
inline bool autoAllowed(Api api, const QList<Mode>& modes, const QString& device = QString()) {
    // the GV-USB2 direct: Auto = the source's standard, detected
    if (api != Api::AvFoundation || isGvusb2Direct(device)) {
        return true;
    }
    for (const Mode& mode : modes) {
        if (mode.width > 0) {
            return false;
        }
    }
    return true;
}
inline QStringList withoutAuto(QStringList choices) {
    if (choices.size() > 1) {
        choices.removeAll(kAuto);
    }
    return choices;
}

inline QStringList formatChoices(const QList<Mode>& modes) {
    QStringList formats{kAuto};
    for (const Mode& mode : modes) {
        if (!mode.format.isEmpty() && !formats.contains(mode.format)) {
            formats << mode.format;
        }
    }
    return formats;
}

// largest first
inline QStringList sizeChoices(const QList<Mode>& modes, const QString& format) {
    QList<Mode> matching;
    for (const Mode& mode : modes) {
        if (mode.width > 0 && (format == kAuto || format.isEmpty() || mode.format.isEmpty() || mode.format == format)) {
            matching << mode;
        }
    }
    std::stable_sort(matching.begin(), matching.end(), [](const Mode& a, const Mode& b) {
        return qint64(a.width) * a.height > qint64(b.width) * b.height;
    });
    QStringList sizes{kAuto};
    for (const Mode& mode : matching) {
        if (!sizes.contains(mode.size())) {
            sizes << mode.size();
        }
    }
    return sizes;
}

// the usual capture rates the device can do at that format / size; all of
// them when the API lists no rates (V4L2)
inline QStringList rateChoices(const QList<Mode>& modes, const QString& format, const QString& size, const QString& device = QString()) {
    static const QList<QPair<QString, double>> common{
        {QStringLiteral("60"), 60.0}, {QStringLiteral("59.94"), 60000.0 / 1001}, {QStringLiteral("50"), 50.0},
        {QStringLiteral("30"), 30.0}, {QStringLiteral("29.97"), 30000.0 / 1001}, {QStringLiteral("25"), 25.0},
        {QStringLiteral("24"), 24.0}, {QStringLiteral("23.976"), 24000.0 / 1001}};
    QStringList rates{kAuto};
    bool listed = false;
    double low = 1e9;
    double high = 0;
    for (const Mode& mode : modes) {
        if ((format != kAuto && !format.isEmpty() && !mode.format.isEmpty() && mode.format != format)
            || (size != kAuto && !size.isEmpty() && mode.size() != size) || mode.maxFps <= 0) {
            continue;
        }
        listed = true;
        low = qMin(low, mode.minFps);
        high = qMax(high, mode.maxFps);
    }
    // dshow reports 60.0002 / 29.97 for the NTSC rates: a little slack. The
    // GV-USB2 direct's rates are exact (no 30 beside its 29.97)
    const double slack = isGvusb2Direct(device) ? 0.001 : 0.05;
    for (const auto& rate : common) {
        if (!listed || (rate.second >= low - slack && rate.second <= high + slack)) {
            rates << rate.first;
        }
    }
    return rates;
}

// "59.94" -> "60000/1001" (exact rational for the API)
inline QString rateArgument(const QString& choice) {
    if (choice == QStringLiteral("59.94")) return QStringLiteral("60000/1001");
    if (choice == QStringLiteral("29.97")) return QStringLiteral("30000/1001");
    if (choice == QStringLiteral("23.976")) return QStringLiteral("24000/1001");
    return choice;
}

// ---- GV-USB2, direct (macOS)
//
// The I-O DATA GV-USB2 without a driver or a camera extension: on macOS no
// driver claims the stick, so gvusb2-capture (GV-USB2-Universal, libusb)
// drives it itself - no admin rights, nothing to install - and writes one
// live Matroska stream: the picture (rawvideo UYVY 720x576 / 720x480,
// interlaced, top field first) and the line input (PCM 48 kHz stereo)
// together, timestamped (gvusb2-capture --mkv). ffmpeg reads it from a pipe
// (the preview) or a FIFO (the vrecord script's recordings,
// _uvc_gvusb2_input).
//
// Listed as "GV-USB2" (video) and "GV-USB2 Audio" (the stick's line input,
// in the same stream), so choosing the video picks the audio
// (pairedAudioDevice). Another audio device is opened beside it
// (AVFoundation); "None" records a silent track. The stick serves one
// program at a time.
//
// Its input (Composite / S-Video) and picture controls are the Device
// controls panel's, as with a driver: the panel writes them to a file that
// the capturing gvusb2-capture follows within 250 ms, and that process
// writes the signal status to another (Gvusb2Controls / Gvusb2Status below;
// GV-USB2-Universal src/tools/shared-controls.h). They are the device's,
// kept for every program and the next capture.

inline const QString kGvusb2Prefix = QStringLiteral("gvusb2:");
inline const QString kGvusb2Video = QStringLiteral("gvusb2:video");
inline const QString kGvusb2Audio = QStringLiteral("gvusb2:audio");

// the video device (gvusb2:video; any gvusb2: id but the audio's)
inline bool isGvusb2Direct(const QString& id) {
    return id.startsWith(kGvusb2Prefix) && id != kGvusb2Audio;
}

// a saved video device id as listed now: the GV-USB2 direct's first ids
// (gvusb2:composite / gvusb2:svideo, one per input, before the input became
// a device control) are the device
inline QString currentDeviceId(const QString& id) {
    return isGvusb2Direct(id) ? kGvusb2Video : id;
}

inline QList<Device> gvusb2VideoDevices() {
    return {{QStringLiteral("GV-USB2"), kGvusb2Video}};
}

// the picture controls, in shared-controls.h's order and with its ranges
// and defaults (libgvusb2's calibrated levels)
struct Gvusb2Control {
    const char* key;     // in the controls file
    const char* label;   // in the panel (its command-line name lowercased)
    int maximum;         // minimum 0
    int defaultValue;
};
inline constexpr Gvusb2Control kGvusb2Controls[] = {
    {"brightness", "Brightness", 255, 128},
    {"contrast", "Contrast", 255, 100},
    {"saturation", "Saturation", 255, 128},
    {"hue", "Hue", 255, 128},
    {"sharpness", "Sharpness", 15, 0},
};
inline constexpr int kGvusb2ControlCount = int(sizeof(kGvusb2Controls) / sizeof(kGvusb2Controls[0]));

struct Gvusb2Controls {
    bool svideo = false;
    int values[kGvusb2ControlCount] = {128, 100, 128, 128, 0};
};

// what the capturing gvusb2-capture last wrote
struct Gvusb2Status {
    bool read = false;        // there is a status file
    bool fresh = false;       // written in the last 3 s (a capture runs or just ended)
    qint64 pid = 0;           // the gvusb2-capture that wrote it
    bool streaming = false;   // it captures (0: its last word, at its stop)
    bool pal = false;         // the standard it captures in
    bool svideo = false;      // the input it takes
    bool present = false;     // video on that input
    bool locked = false;      // sync locked
    bool is50hz = false;      // the source's field rate (PAL-family)
    quint64 frames = 0;
    quint64 missing = 0;
};

// the folder of both files: ~/Library/Application Support/GV-USB2-Universal
// on macOS, ${XDG_CONFIG_HOME:-~/.config}/gvusb2-universal elsewhere, or
// GVUSB2_SHARED_DIR (also for gvusb2-capture: tests). Defined in Platform.cpp
QString gvusb2SharedDir();
Gvusb2Controls gvusb2LoadControls();   // the defaults where the file has none
bool gvusb2SaveControls(const Gvusb2Controls& controls, QString* errorMessage);
Gvusb2Status gvusb2LoadStatus();

inline Device gvusb2AudioDevice() {
    return {QStringLiteral("GV-USB2 Audio"), kGvusb2Audio};
}

// what the stick sends: PAL and NTSC, each at its one rate, as the picture
// and as the VBI frame (gvusb2-capture --vbi: the picture with 32 rows of
// VBI lines on top, 720x608 / 720x512, the D-10 rasters)
inline QList<Mode> gvusb2Modes() {
    Mode pal;
    pal.format = QStringLiteral("uyvy422");
    pal.width = 720;
    pal.height = 576;
    pal.minFps = pal.maxFps = 25.0;
    Mode ntsc = pal;
    ntsc.height = 480;
    ntsc.minFps = ntsc.maxFps = 30000.0 / 1001;
    Mode palVbi = pal;
    palVbi.height = 608;
    Mode ntscVbi = ntsc;
    ntscVbi.height = 512;
    return {pal, ntsc, palVbi, ntscVbi};
}

// the VBI frame asked for (720x608 / 720x512: gvusb2-capture --vbi)
inline bool gvusb2Vbi(const QString& size) {
    return size == QStringLiteral("720x608") || size == QStringLiteral("720x512");
}

// the standard the size or rate asks for: "pal", "ntsc", or empty (Auto:
// gvusb2-capture detects the source's)
inline QString gvusb2Standard(const QString& size, const QString& rate) {
    if (size == QStringLiteral("720x576") || size == QStringLiteral("720x608")) return QStringLiteral("pal");
    if (size == QStringLiteral("720x480") || size == QStringLiteral("720x512")) return QStringLiteral("ntsc");
    if (rate == QStringLiteral("25")) return QStringLiteral("pal");
    if (rate == QStringLiteral("29.97")) return QStringLiteral("ntsc");
    return QString();
}

// gvusb2-capture's arguments: the stream to output ("-" = stdout)
// (the input and picture controls: the shared controls file, so the panel
// adjusts the running capture)
inline QStringList gvusb2CaptureArguments(const QString& audioDevice, const QString& size, const QString& rate,
                                          const QString& output) {
    QStringList args{QStringLiteral("--mkv"), QStringLiteral("--stats-interval"), QStringLiteral("0")};
    const QString standard = gvusb2Standard(size, rate);
    if (!standard.isEmpty()) {
        args << QStringLiteral("--standard") << standard;
    }
    if (gvusb2Vbi(size)) {
        args << QStringLiteral("--vbi");
    }
    if (audioDevice != kGvusb2Audio) {
        args << QStringLiteral("--no-audio");
    }
    args << QStringLiteral("-o") << output;
    return args;
}

// ffmpeg's input for the stream at 'input' (pipe:0, a FIFO): the stick's
// audio is its second track (input 0), another audio device a second input
inline QStringList gvusb2InputArguments(Api api, const QString& audioDevice, const QString& input, int* audioInput) {
    QStringList args{QStringLiteral("-f"), QStringLiteral("matroska"), QStringLiteral("-thread_queue_size"), QStringLiteral("1024"),
                     QStringLiteral("-i"), input};
    int audio = -1;
    if (audioDevice == kGvusb2Audio) {
        audio = 0;
    } else if (!audioDevice.isEmpty()) {
        switch (api) {
        case Api::AvFoundation:
            args << QStringLiteral("-f") << QStringLiteral("avfoundation") << QStringLiteral("-thread_queue_size") << QStringLiteral("1024")
                 << QStringLiteral("-i") << QStringLiteral("none:%1").arg(audioDevice);
            break;
        case Api::DShow:
            args << QStringLiteral("-f") << QStringLiteral("dshow") << QStringLiteral("-thread_queue_size") << QStringLiteral("1024")
                 << QStringLiteral("-i") << QStringLiteral("audio=%1").arg(audioDevice);
            break;
        case Api::V4l2:
            args << QStringLiteral("-f") << QStringLiteral("alsa") << QStringLiteral("-thread_queue_size") << QStringLiteral("1024")
                 << QStringLiteral("-i") << audioDevice;
            break;
        }
        audio = 1;
    }
    if (audioInput) {
        *audioInput = audio;
    }
    return args;
}

// ---- the capture input

struct Settings {
    QString videoDevice;
    QString audioDevice;   // empty: none
    QString format = kAuto;
    QString size = kAuto;
    QString rate = kAuto;
    // DirectShow, the live preview: the device may change the frame size
    // while it runs (the GV-USB2 following PAL/NTSC) and ffmpeg follows it
    // (ffmpeg-ma's dshow allow_format_change) - the preview runs on. Never
    // for a recording: a file keeps the standard it started with
    bool followFormat = false;
};

// ffmpeg input arguments for the device; *audioInput = the input index that
// carries the audio (-1: none - the caller adds silence if it needs a track)
inline QStringList inputArguments(Api api, const Settings& s, int* audioInput) {
    if (isGvusb2Direct(s.videoDevice)) {
        // gvusb2-capture's stream on stdin (gvusb2CaptureArguments)
        return gvusb2InputArguments(api, s.audioDevice, QStringLiteral("pipe:0"), audioInput);
    }
    QStringList args;
    const bool haveFormat = !s.format.isEmpty() && s.format != kAuto;
    const bool haveSize = !s.size.isEmpty() && s.size != kAuto;
    const bool haveRate = !s.rate.isEmpty() && s.rate != kAuto;
    int audio = -1;
    switch (api) {
    case Api::DShow:
        // a large real-time buffer: DirectShow drops frames once it fills
        args << QStringLiteral("-f") << QStringLiteral("dshow")
             << QStringLiteral("-rtbufsize") << QStringLiteral("1024M")
             << QStringLiteral("-thread_queue_size") << QStringLiteral("1024");
        if (haveFormat) {
            args << (isDshowCodec(s.format) ? QStringLiteral("-vcodec") : QStringLiteral("-pixel_format")) << s.format;
        }
        if (haveSize) {
            args << QStringLiteral("-video_size") << s.size;
        }
        if (haveRate) {
            args << QStringLiteral("-framerate") << rateArgument(s.rate);
        }
        if (s.followFormat) {
            args << QStringLiteral("-allow_format_change") << QStringLiteral("1");
        }
        args << QStringLiteral("-i")
             << (s.audioDevice.isEmpty() ? QStringLiteral("video=%1").arg(s.videoDevice)
                                         : QStringLiteral("video=%1:audio=%2").arg(s.videoDevice, s.audioDevice));
        audio = s.audioDevice.isEmpty() ? -1 : 0;
        break;
    case Api::AvFoundation:
        args << QStringLiteral("-f") << QStringLiteral("avfoundation")
             << QStringLiteral("-thread_queue_size") << QStringLiteral("1024");
        if (haveFormat) {
            args << QStringLiteral("-pixel_format") << s.format;
        }
        if (haveSize) {
            args << QStringLiteral("-video_size") << s.size;
        }
        if (haveRate) {
            args << QStringLiteral("-framerate") << rateArgument(s.rate);
        }
        args << QStringLiteral("-i") << QStringLiteral("%1:%2").arg(s.videoDevice, s.audioDevice.isEmpty() ? QStringLiteral("none") : s.audioDevice);
        audio = s.audioDevice.isEmpty() ? -1 : 0;
        break;
    case Api::V4l2:
        args << QStringLiteral("-f") << QStringLiteral("v4l2")
             << QStringLiteral("-thread_queue_size") << QStringLiteral("1024");
        if (haveFormat) {
            args << QStringLiteral("-input_format") << s.format;
        }
        if (haveSize) {
            args << QStringLiteral("-video_size") << s.size;
        }
        if (haveRate) {
            args << QStringLiteral("-framerate") << rateArgument(s.rate);
        }
        args << QStringLiteral("-i") << s.videoDevice;
        if (!s.audioDevice.isEmpty()) {
            args << QStringLiteral("-f") << QStringLiteral("alsa")
                 << QStringLiteral("-thread_queue_size") << QStringLiteral("1024")
                 << QStringLiteral("-i") << s.audioDevice;
            audio = 1;
        }
        break;
    }
    if (audioInput) {
        *audioInput = audio;
    }
    return args;
}

// the arguments that list a device's modes
inline QStringList modeListArguments(Api api, const QString& videoDevice) {
    switch (api) {
    case Api::DShow:
        return {QStringLiteral("-hide_banner"), QStringLiteral("-list_options"), QStringLiteral("true"),
                QStringLiteral("-f"), QStringLiteral("dshow"), QStringLiteral("-i"), QStringLiteral("video=%1").arg(videoDevice)};
    case Api::AvFoundation:
        // an impossible rate: the device refuses and lists what it supports
        return {QStringLiteral("-hide_banner"), QStringLiteral("-f"), QStringLiteral("avfoundation"),
                QStringLiteral("-framerate"), QStringLiteral("1"), QStringLiteral("-i"), QStringLiteral("%1:none").arg(videoDevice)};
    case Api::V4l2:
        break;
    }
    return {QStringLiteral("-hide_banner"), QStringLiteral("-f"), QStringLiteral("v4l2"),
            QStringLiteral("-list_formats"), QStringLiteral("all"), QStringLiteral("-i"), videoDevice};
}

// AVFoundation's pixel formats: listed once a mode is valid, so this opens
// the first listed mode with a format no device offers, for one frame
inline QStringList avfFormatListArguments(const QString& videoDevice, const Mode& mode) {
    return {QStringLiteral("-hide_banner"), QStringLiteral("-f"), QStringLiteral("avfoundation"),
            QStringLiteral("-pixel_format"), QStringLiteral("yuv420p10le"),
            QStringLiteral("-video_size"), mode.size(),
            QStringLiteral("-framerate"), QString::number(mode.maxFps, 'f', 6),
            QStringLiteral("-i"), QStringLiteral("%1:none").arg(videoDevice),
            QStringLiteral("-frames:v"), QStringLiteral("1"), QStringLiteral("-f"), QStringLiteral("null"), QStringLiteral("-")};
}

inline QStringList parsePixelFormatsFor(Api api, const QString& text) {
    return api == Api::AvFoundation ? parseAvfPixelFormats(text) : QStringList();
}

inline QList<Mode> parseModes(Api api, const QString& text) {
    switch (api) {
    case Api::DShow: return parseDshowModes(text);
    case Api::AvFoundation: return parseAvfModes(text);
    case Api::V4l2: break;
    }
    return parseV4l2Modes(text);
}

}  // namespace Uvc
