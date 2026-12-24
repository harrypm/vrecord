#pragma once

#include <QString>
#include <QStringList>
#include <QVector>

#include <array>
#include <cstdint>
#include <functional>
#include <memory>

struct IDeckLink;
struct IDeckLinkConfiguration;

struct DeckLinkDeviceInfo {
    QString displayName;      // label for the GUI combos
    QString ffmpegName;       // IDeckLink::GetDisplayName - what ffmpeg's -i / -f decklink matches
    QString modelName;        // IDeckLink::GetModelName
    qint64 persistentId = 0;
    qint64 videoInputConnections = 0;
    qint64 videoOutputConnections = 0;
    qint64 audioInputConnections = 0;   // BMDAudioConnection bit field
    bool supportsInputFormatDetection = false;
    bool supportsFullDuplex = false;   // capture and playout at the same time
    // VBI lines into the captured picture: the card answers for
    // bmdDeckLinkConfigVANCSourceLine1Mapping (seen: a DeckLink SDI 4K answers too)
    bool supportsVbiLineMapping = false;
};

// VBI lines carried into the captured picture (which inputs a card does this
// on depends on the model): the DeckLink SDK's bmdDeckLinkConfigVANCSourceLine1-3
// Mapping ("up to three lines of VANC to be transferred to or from the active
// picture on capture", lines 1-30, 0 = off). The SDK reverts a configuration
// change when its interface is released (WriteConfigurationToPreferences
// would keep it, for every application, and needs admin rights), so the
// mapping holds while this object lives: from before ffmpeg opens the card
// until the capture ends. Destroyed: the lines go back to what the card had.
class DeckLinkVbiLineHold {
public:
    ~DeckLinkVbiLineHold();
    DeckLinkVbiLineHold(const DeckLinkVbiLineHold&) = delete;
    DeckLinkVbiLineHold& operator=(const DeckLinkVbiLineHold&) = delete;
    QString deviceName() const { return m_device; }
    std::array<int, 3> lines() const { return m_lines; }   // as the card reads them back

private:
    friend class DeckLinkDiscovery;
    DeckLinkVbiLineHold() = default;
    struct Com;
    std::unique_ptr<Com> m_com;   // COM stays initialised for the interface (Windows)
    IDeckLinkConfiguration* m_configuration = nullptr;
    std::array<int, 3> m_previous{{0, 0, 0}};
    std::array<int, 3> m_lines{{0, 0, 0}};
    QString m_device;
};

class DeckLinkDiscovery {
public:
    static QVector<DeckLinkDeviceInfo> enumerateDevices(QString* errorMessage = nullptr);
    static QStringList connectionNamesFromMask(qint64 mask);
    // audio inputs the card has, in the shell's AUDIO_INPUT_OPTIONS spelling
    static QStringList audioInputNamesFromMask(qint64 mask);
    // deviceName: the ffmpeg/display name stored in the config (model names
    // from older configs still match)
    static bool applyOutputConnection(const QString& deviceName, const QString& connectionName, QString* errorMessage = nullptr);
    // the output connector "Auto": the connector that carries the mode -
    // SD: Composite (the driver pairs S-Video with it and keeps HDMI / SDI
    // on), else S-Video, else Component; HD up to 1080 lines: Component;
    // larger: a digital output. The first the card takes wins; none: the
    // card is left as it was. *applied names the connectors now on (as the
    // card reads them back).
    static bool applyOutputConnectionsForMode(const QString& deviceName, bool sd, int height, QString* applied,
                                              QString* errorMessage = nullptr);
    // whether a connector can carry a mode at all (Composite / S-Video: SD only)
    static bool connectionCarriesMode(const QString& connectionName, bool sd, int height);
    static QString activeOutputModeFourCC(const QString& deviceName, QString* errorMessage = nullptr);
    // display modes the device can play out, as ffmpeg format codes
    // ('ntsc', 'Hp50', '4k30', ...)
    static QStringList outputModeCodes(const QString& deviceName, QString* errorMessage = nullptr);
    // display modes the device can capture, as ffmpeg format codes
    static QStringList inputModeCodes(const QString& deviceName, QString* errorMessage = nullptr);
    // allowStale: return the detected mode without requiring the lock flag.
    // The Intensity Pro 4K reports 'locked: NO' even mid-capture while the
    // detected mode is live; idle, the driver keeps the last detected mode.
    static QString detectInputFormatCode(const QString& deviceName, QString* errorMessage = nullptr, bool allowStale = false);
    // the card's own view of its input, for diagnosis: signal lock, the mode
    // it detected, the mode it is capturing and what holds it
    static QString inputStatusText(const QString& deviceName);
    // Desktop Video driver / API version ("15.3"), empty if not installed
    static QString driverVersion();
    // the VBI lines into the picture (see DeckLinkVbiLineHold): set on
    // the card and held until the returned object is destroyed. null: the
    // card does not take them (errorMessage says why)
    static std::unique_ptr<DeckLinkVbiLineHold> holdVbiLines(const QString& deviceName, const std::array<int, 3>& lines,
                                                             QString* errorMessage = nullptr);

private:
    static bool withDevice(const QString& deviceName, const std::function<bool(IDeckLink*)>& action, QString* errorMessage);
    static bool applyConnection(const QString& deviceName, std::int64_t configurationId, const QString& connectionName, QString* errorMessage);
};
