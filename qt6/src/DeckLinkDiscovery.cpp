#include "DeckLinkDiscovery.h"

#include <QScopeGuard>
#include <QStringList>

#include "DeckLinkPlatform.h"

using namespace DeckLinkPlatform;

namespace {
QString deviceDisplayName(IDeckLink* deckLink) {
    return takeString([&](DLString* name) { return deckLink->GetDisplayName(name); });
}

QString deviceModelName(IDeckLink* deckLink) {
    return takeString([&](DLString* name) { return deckLink->GetModelName(name); });
}

// display modes are fourCCs ('ntsc', 'Hp25', '4k30', ...): decode the four
// bytes and trim the padding to get the ffmpeg format_code name
QString fourCC(qint64 value) {
    QString code;
    for (int shift = 24; shift >= 0; shift -= 8) {
        const char character = static_cast<char>((value >> shift) & 0xFF);
        if (character != ' ' && character != '\0') {
            code += QLatin1Char(character);
        }
    }
    return code;
}

IDeckLinkIterator* createIterator(QString* errorMessage) {
    HRESULT hr = S_OK;
    IDeckLinkIterator* iterator = DeckLinkPlatform::createIterator(&hr);
    if (!iterator) {
        if (errorMessage) {
            *errorMessage = QStringLiteral("DeckLink drivers not found (Blackmagic Desktop Video is not installed or the iterator could not be created, 0x%1).")
                                .arg(QString::number(static_cast<uint>(hr), 16));
        }
        return nullptr;
    }
    return iterator;
}

int64_t connectionMaskForName(const QString& name) {
    if (name == QStringLiteral("SDI")) return bmdVideoConnectionSDI;
    if (name == QStringLiteral("HDMI")) return bmdVideoConnectionHDMI;
    if (name == QStringLiteral("Optical SDI")) return bmdVideoConnectionOpticalSDI;
    if (name == QStringLiteral("Component")) return bmdVideoConnectionComponent;
    if (name == QStringLiteral("Composite")) return bmdVideoConnectionComposite;
    if (name == QStringLiteral("S-Video")) return bmdVideoConnectionSVideo;
    return 0;
}
}

QVector<DeckLinkDeviceInfo> DeckLinkDiscovery::enumerateDevices(QString* errorMessage) {
    QVector<DeckLinkDeviceInfo> devices;
    ComScope com;
    if (!com.ok()) {
        if (errorMessage) {
            *errorMessage = QStringLiteral("Failed to initialize COM for DeckLink discovery.");
        }
        return devices;
    }
    IDeckLinkIterator* iterator = createIterator(errorMessage);
    if (!iterator) {
        return devices;
    }

    IDeckLink* deckLink = nullptr;
    int index = 1;
    while (iterator->Next(&deckLink) == S_OK && deckLink) {
        DeckLinkDeviceInfo info;
        info.modelName = deviceModelName(deckLink);
        if (info.modelName.isEmpty()) {
            info.modelName = QStringLiteral("Unknown DeckLink");
        }
        info.ffmpegName = deviceDisplayName(deckLink);
        if (info.ffmpegName.isEmpty()) {
            info.ffmpegName = info.modelName;
        }

        IDeckLinkProfileAttributes* attributes = nullptr;
        if (deckLink->QueryInterface(IID_IDeckLinkProfileAttributes, reinterpret_cast<void**>(&attributes)) == S_OK && attributes) {
            DLInt value = 0;
            if (attributes->GetInt(BMDDeckLinkPersistentID, &value) == S_OK) {
                info.persistentId = value;
            }
            if (attributes->GetInt(BMDDeckLinkVideoInputConnections, &value) == S_OK) {
                info.videoInputConnections = value;
            }
            if (attributes->GetInt(BMDDeckLinkVideoOutputConnections, &value) == S_OK) {
                info.videoOutputConnections = value;
            }
            if (attributes->GetInt(BMDDeckLinkAudioInputConnections, &value) == S_OK) {
                info.audioInputConnections = value;
            }
            if (attributes->GetInt(BMDDeckLinkDuplex, &value) == S_OK) {
                info.supportsFullDuplex = (value == bmdDuplexFull);
            }
            DLBool flag = false;
            if (attributes->GetFlag(BMDDeckLinkSupportsInputFormatDetection, &flag) == S_OK) {
                info.supportsInputFormatDetection = bool(flag);
            }
            attributes->Release();
        }
        IDeckLinkConfiguration* configuration = nullptr;
        if (deckLink->QueryInterface(IID_IDeckLinkConfiguration, reinterpret_cast<void**>(&configuration)) == S_OK && configuration) {
            DLInt line = 0;
            info.supportsVbiLineMapping = configuration->GetInt(bmdDeckLinkConfigVANCSourceLine1Mapping, &line) == S_OK;
            configuration->Release();
        }

        info.displayName = info.ffmpegName == info.modelName
            ? QStringLiteral("%1 [%2]").arg(info.ffmpegName, QString::number(index))
            : QStringLiteral("%1 (%2) [%3]").arg(info.ffmpegName, info.modelName, QString::number(index));
        devices.push_back(info);
        deckLink->Release();
        deckLink = nullptr;
        ++index;
    }
    iterator->Release();
    if (devices.isEmpty() && errorMessage && errorMessage->isEmpty()) {
        *errorMessage = QStringLiteral("No DeckLink devices found - check the card is seated and Desktop Video Setup can see it.");
    }
    return devices;
}

bool DeckLinkDiscovery::withDevice(const QString& deviceName, const std::function<bool(IDeckLink*)>& action, QString* errorMessage) {
    ComScope com;
    if (!com.ok()) {
        if (errorMessage) {
            *errorMessage = QStringLiteral("Failed to initialize COM for DeckLink access.");
        }
        return false;
    }
    // exact display-name match first (distinguishes "DeckLink Duo (1)" from
    // "(2)"), then the model name older configs stored
    for (int pass = 0; pass < 2; ++pass) {
        IDeckLinkIterator* iterator = createIterator(errorMessage);
        if (!iterator) {
            return false;
        }
        auto releaseIterator = qScopeGuard([iterator] { iterator->Release(); });
        IDeckLink* deckLink = nullptr;
        while (iterator->Next(&deckLink) == S_OK && deckLink) {
            auto releaseDevice = qScopeGuard([deckLink] { deckLink->Release(); });
            const QString candidate = pass == 0 ? deviceDisplayName(deckLink) : deviceModelName(deckLink);
            if (candidate == deviceName) {
                return action(deckLink);
            }
            deckLink = nullptr;
        }
    }
    if (errorMessage && errorMessage->isEmpty()) {
        *errorMessage = QStringLiteral("DeckLink device not found: %1").arg(deviceName);
    }
    return false;
}

QStringList DeckLinkDiscovery::connectionNamesFromMask(qint64 mask) {
    QStringList names;
    const struct { qint64 bit; const char* name; } mapping[] = {
        {bmdVideoConnectionSDI, "SDI"},
        {bmdVideoConnectionHDMI, "HDMI"},
        {bmdVideoConnectionOpticalSDI, "Optical SDI"},
        {bmdVideoConnectionComponent, "Component"},
        {bmdVideoConnectionComposite, "Composite"},
        {bmdVideoConnectionSVideo, "S-Video"},
    };
    for (const auto& entry : mapping) {
        if (mask & entry.bit) {
            names << QLatin1String(entry.name);
        }
    }
    return names;
}

QStringList DeckLinkDiscovery::audioInputNamesFromMask(qint64 mask) {
    QStringList names;
    const struct { qint64 bit; const char* name; } mapping[] = {
        {bmdAudioConnectionEmbedded, "SDI Embedded Audio"},
        {bmdAudioConnectionAESEBU, "Digital Audio (AES/EBU)"},
        {bmdAudioConnectionAnalog, "Analog"},
        {bmdAudioConnectionAnalogXLR, "Analog (XLR)"},
        {bmdAudioConnectionAnalogRCA, "Analog (RCA)"},
        {bmdAudioConnectionMicrophone, "Microphone"},
    };
    for (const auto& entry : mapping) {
        if (mask & entry.bit) {
            names << QLatin1String(entry.name);
        }
    }
    return names;
}

QStringList DeckLinkDiscovery::inputModeCodes(const QString& deviceName, QString* errorMessage) {
    QStringList codes;
    withDevice(deviceName, [&](IDeckLink* deckLink) {
        IDeckLinkInput* input = nullptr;
        if (deckLink->QueryInterface(IID_IDeckLinkInput, reinterpret_cast<void**>(&input)) != S_OK || !input) {
            if (errorMessage) {
                *errorMessage = QStringLiteral("Device %1 has no video input.").arg(deviceName);
            }
            return false;
        }
        auto releaseInput = qScopeGuard([input] { input->Release(); });
        IDeckLinkDisplayModeIterator* modes = nullptr;
        if (input->GetDisplayModeIterator(&modes) != S_OK || !modes) {
            if (errorMessage) {
                *errorMessage = QStringLiteral("Device %1 did not list its input modes.").arg(deviceName);
            }
            return false;
        }
        IDeckLinkDisplayMode* mode = nullptr;
        while (modes->Next(&mode) == S_OK && mode) {
            codes << fourCC(mode->GetDisplayMode());
            mode->Release();
            mode = nullptr;
        }
        modes->Release();
        return true;
    }, errorMessage);
    return codes;
}

QStringList DeckLinkDiscovery::outputModeCodes(const QString& deviceName, QString* errorMessage) {
    QStringList codes;
    withDevice(deviceName, [&](IDeckLink* deckLink) {
        IDeckLinkOutput* output = nullptr;
        if (deckLink->QueryInterface(IID_IDeckLinkOutput, reinterpret_cast<void**>(&output)) != S_OK || !output) {
            if (errorMessage) {
                *errorMessage = QStringLiteral("Device %1 has no video output.").arg(deviceName);
            }
            return false;
        }
        auto releaseOutput = qScopeGuard([output] { output->Release(); });
        IDeckLinkDisplayModeIterator* modes = nullptr;
        if (output->GetDisplayModeIterator(&modes) != S_OK || !modes) {
            if (errorMessage) {
                *errorMessage = QStringLiteral("Device %1 did not list its output modes.").arg(deviceName);
            }
            return false;
        }
        IDeckLinkDisplayMode* mode = nullptr;
        while (modes->Next(&mode) == S_OK && mode) {
            codes << fourCC(mode->GetDisplayMode());
            mode->Release();
            mode = nullptr;
        }
        modes->Release();
        return true;
    }, errorMessage);
    return codes;
}

QString DeckLinkDiscovery::detectInputFormatCode(const QString& deviceName, QString* errorMessage, bool allowStale) {
    QString detected;
    withDevice(deviceName, [&](IDeckLink* deckLink) {
        IDeckLinkStatus* status = nullptr;
        if (deckLink->QueryInterface(IID_IDeckLinkStatus, reinterpret_cast<void**>(&status)) != S_OK || !status) {
            if (errorMessage) {
                *errorMessage = QStringLiteral("Device %1 does not expose the status interface.").arg(deviceName);
            }
            return false;
        }
        DLInt locked = 0;
        DLInt mode = 0;
        const bool signalLocked = status->GetInt(bmdDeckLinkStatusVideoInputSignalLocked, &locked) == S_OK && locked != 0;
        const bool modeDetected = status->GetInt(bmdDeckLinkStatusDetectedVideoInputMode, &mode) == S_OK;
        status->Release();
        if ((!signalLocked && !allowStale) || !modeDetected || mode == 0) {
            if (errorMessage) {
                *errorMessage = QStringLiteral("No input signal detected on %1.").arg(deviceName);
            }
            return false;
        }
        detected = fourCC(mode);
        return true;
    }, errorMessage);
    return detected;
}

QString DeckLinkDiscovery::inputStatusText(const QString& deviceName) {
    QString text;
    withDevice(deviceName, [&](IDeckLink* deckLink) {
        IDeckLinkStatus* status = nullptr;
        if (deckLink->QueryInterface(IID_IDeckLinkStatus, reinterpret_cast<void**>(&status)) != S_OK || !status) {
            text = QStringLiteral("no status interface");
            return false;
        }
        auto releaseStatus = qScopeGuard([status] { status->Release(); });
        QStringList parts;
        DLBool locked = false;
        if (status->GetFlag(bmdDeckLinkStatusVideoInputSignalLocked, &locked) == S_OK) {
            parts << QStringLiteral("signal locked: %1").arg(locked ? QStringLiteral("yes") : QStringLiteral("no"));
        }
        DLInt value = 0;
        if (status->GetInt(bmdDeckLinkStatusDetectedVideoInputMode, &value) == S_OK) {
            parts << QStringLiteral("detected mode: %1").arg(value ? fourCC(value) : QStringLiteral("none"));
        }
        if (status->GetInt(bmdDeckLinkStatusCurrentVideoInputMode, &value) == S_OK) {
            parts << QStringLiteral("capturing as: %1").arg(value ? fourCC(value) : QStringLiteral("nothing"));
        }
        if (status->GetInt(bmdDeckLinkStatusBusy, &value) == S_OK) {
            QStringList busy;
            if (value & bmdDeviceCaptureBusy) busy << QStringLiteral("capture");
            if (value & bmdDevicePlaybackBusy) busy << QStringLiteral("playback");
            if (value & bmdDeviceSerialPortBusy) busy << QStringLiteral("serial port");
            parts << QStringLiteral("in use for: %1").arg(busy.isEmpty() ? QStringLiteral("nothing") : busy.join(QStringLiteral(", ")));
        }
        if (status->GetInt(bmdDeckLinkStatusCurrentVideoOutputMode, &value) == S_OK && value) {
            parts << QStringLiteral("output mode: %1").arg(fourCC(value));
        }
        text = parts.join(QStringLiteral("; "));
        return true;
    }, nullptr);
    return text;
}

QString DeckLinkDiscovery::activeOutputModeFourCC(const QString& deviceName, QString* errorMessage) {
    QString modeCode;
    withDevice(deviceName, [&](IDeckLink* deckLink) {
        IDeckLinkStatus* status = nullptr;
        if (deckLink->QueryInterface(IID_IDeckLinkStatus, reinterpret_cast<void**>(&status)) != S_OK || !status) {
            if (errorMessage) {
                *errorMessage = QStringLiteral("Device %1 does not expose the status interface.").arg(deviceName);
            }
            return false;
        }
        DLInt activeMode = 0;
        const bool ok = status->GetInt(bmdDeckLinkStatusCurrentVideoOutputMode, &activeMode) == S_OK;
        status->Release();
        if (!ok) {
            if (errorMessage) {
                *errorMessage = QStringLiteral("Device %1 did not report its active output mode.").arg(deviceName);
            }
            return false;
        }
        modeCode = fourCC(activeMode);
        return true;
    }, errorMessage);
    return modeCode;
}

bool DeckLinkDiscovery::applyOutputConnection(const QString& deviceName, const QString& connectionName, QString* errorMessage) {
    return applyConnection(deviceName, bmdDeckLinkConfigVideoOutputConnection, connectionName, errorMessage);
}

bool DeckLinkDiscovery::connectionCarriesMode(const QString& connectionName, bool sd, int height) {
    if (connectionName == QStringLiteral("Composite") || connectionName == QStringLiteral("S-Video")) {
        return sd;
    }
    if (connectionName == QStringLiteral("Component")) {
        return height <= 1080;
    }
    return true;   // SDI, HDMI, optical SDI
}

bool DeckLinkDiscovery::applyOutputConnectionsForMode(const QString& deviceName, bool sd, int height, QString* applied,
                                                      QString* errorMessage) {
    return withDevice(deviceName, [&](IDeckLink* deckLink) {
        DLInt supported = 0;
        IDeckLinkProfileAttributes* attributes = nullptr;
        if (deckLink->QueryInterface(IID_IDeckLinkProfileAttributes, reinterpret_cast<void**>(&attributes)) == S_OK && attributes) {
            attributes->GetInt(BMDDeckLinkVideoOutputConnections, &supported);
            attributes->Release();
        }
        IDeckLinkConfiguration* configuration = nullptr;
        if (deckLink->QueryInterface(IID_IDeckLinkConfiguration, reinterpret_cast<void**>(&configuration)) != S_OK || !configuration) {
            if (errorMessage) {
                *errorMessage = QStringLiteral("Device %1 does not expose the DeckLink configuration interface.").arg(deviceName);
            }
            return false;
        }
        auto release = qScopeGuard([configuration] { configuration->Release(); });
        // the output connection takes ONE connector (a mask of several is
        // refused, E_INVALIDARG); the driver keeps the digital outputs on and
        // pairs its analog outputs itself - on an Intensity Pro 4K Composite
        // reads back as HDMI + Composite + S-Video, Component as HDMI +
        // Component. So: SD on the composite group, HD up to 1080 lines on
        // Component, anything else on a digital output
        QList<DLInt> candidates;
        if (sd) {
            candidates << bmdVideoConnectionComposite << bmdVideoConnectionSVideo << bmdVideoConnectionComponent;
        } else if (height <= 1080) {
            candidates << bmdVideoConnectionComponent;
        }
        candidates << bmdVideoConnectionHDMI << bmdVideoConnectionSDI << bmdVideoConnectionOpticalSDI;
        for (const DLInt connection : candidates) {
            if (!(supported & connection) || FAILED(configuration->SetInt(bmdDeckLinkConfigVideoOutputConnection, connection))) {
                continue;
            }
            DLInt readback = 0;
            if (configuration->GetInt(bmdDeckLinkConfigVideoOutputConnection, &readback) == S_OK && (readback & connection) == connection) {
                configuration->WriteConfigurationToPreferences();
                if (applied) {
                    *applied = connectionNamesFromMask(readback).join(QStringLiteral(" + "));
                }
                return true;
            }
        }
        DLInt current = 0;
        configuration->GetInt(bmdDeckLinkConfigVideoOutputConnection, &current);
        if (errorMessage) {
            *errorMessage = QStringLiteral("%1 took none of the output connectors for this standard; it stays on %2")
                                .arg(deviceName, connectionNamesFromMask(current).join(QStringLiteral(" + ")));
        }
        return false;
    }, errorMessage);
}

bool DeckLinkDiscovery::applyConnection(const QString& deviceName, std::int64_t configurationId, const QString& connectionName, QString* errorMessage) {
    const int64_t connectionMask = connectionMaskForName(connectionName);
    if (connectionMask == 0) {
        if (errorMessage) {
            *errorMessage = QStringLiteral("Unknown video connection: %1").arg(connectionName);
        }
        return false;
    }
    const auto configId = static_cast<BMDDeckLinkConfigurationID>(configurationId);
    const QString direction = configId == bmdDeckLinkConfigVideoInputConnection ? QStringLiteral("input") : QStringLiteral("output");
    return withDevice(deviceName, [&](IDeckLink* deckLink) {
        IDeckLinkConfiguration* configuration = nullptr;
        if (deckLink->QueryInterface(IID_IDeckLinkConfiguration, reinterpret_cast<void**>(&configuration)) != S_OK || !configuration) {
            if (errorMessage) {
                *errorMessage = QStringLiteral("Device %1 does not expose the DeckLink configuration interface.").arg(deviceName);
            }
            return false;
        }
        auto release = qScopeGuard([configuration] { configuration->Release(); });
        const HRESULT setResult = configuration->SetInt(configId, connectionMask);
        if (FAILED(setResult)) {
            if (errorMessage) {
                *errorMessage = QStringLiteral("DeckLink SDK rejected video %1 connection %2 on %3 (0x%4) - the connector may not exist on this device.")
                                    .arg(direction, connectionName, deviceName, QString::number(static_cast<uint>(setResult), 16));
            }
            return false;
        }
        DLInt readback = 0;
        if (configuration->GetInt(configId, &readback) != S_OK || (readback & connectionMask) != connectionMask) {
            if (errorMessage) {
                *errorMessage = QStringLiteral("Video %1 connection %2 on %3 failed SDK readback verification (device reports 0x%4).")
                                    .arg(direction, connectionName, deviceName, QString::number(static_cast<qulonglong>(readback), 16));
            }
            return false;
        }
        configuration->WriteConfigurationToPreferences();
        return true;
    }, errorMessage);
}

QString DeckLinkDiscovery::driverVersion() {
    ComScope com;
    if (!com.ok()) {
        return {};
    }
    IDeckLinkAPIInformation* info = createApiInformation();
    if (!info) {
        return {};
    }
    const QString version = takeString([&](DLString* text) { return info->GetString(BMDDeckLinkAPIVersion, text); });
    info->Release();
    return version;
}

// ---------------------------------------------------------------- VBI lines

struct DeckLinkVbiLineHold::Com {
    ComScope scope;
};

namespace {
constexpr BMDDeckLinkConfigurationID kVbiLineIds[3] = {bmdDeckLinkConfigVANCSourceLine1Mapping, bmdDeckLinkConfigVANCSourceLine2Mapping,
                                                       bmdDeckLinkConfigVANCSourceLine3Mapping};
}

DeckLinkVbiLineHold::~DeckLinkVbiLineHold() {
    if (m_configuration) {
        // as the card had them (releasing reverts them as well: said, not trusted)
        for (int i = 0; i < 3; ++i) {
            m_configuration->SetInt(kVbiLineIds[i], m_previous[size_t(i)]);
        }
        m_configuration->Release();
    }
}

std::unique_ptr<DeckLinkVbiLineHold> DeckLinkDiscovery::holdVbiLines(const QString& deviceName, const std::array<int, 3>& lines,
                                                                     QString* errorMessage) {
    for (int line : lines) {
        if (line < 0 || line > 30) {
            if (errorMessage) {
                *errorMessage = QStringLiteral("VBI line %1 is out of range: the card takes lines 1 to 30 (0 = off).").arg(line);
            }
            return {};
        }
    }
    std::unique_ptr<DeckLinkVbiLineHold> hold(new DeckLinkVbiLineHold);
    hold->m_com.reset(new DeckLinkVbiLineHold::Com);
    if (!hold->m_com->scope.ok()) {
        if (errorMessage) {
            *errorMessage = QStringLiteral("Failed to initialize COM for DeckLink access.");
        }
        return {};
    }
    const bool ok = withDevice(deviceName, [&](IDeckLink* deckLink) {
        IDeckLinkConfiguration* configuration = nullptr;
        if (deckLink->QueryInterface(IID_IDeckLinkConfiguration, reinterpret_cast<void**>(&configuration)) != S_OK || !configuration) {
            if (errorMessage) {
                *errorMessage = QStringLiteral("Device %1 does not expose the DeckLink configuration interface.").arg(deviceName);
            }
            return false;
        }
        auto release = qScopeGuard([configuration] { configuration->Release(); });
        for (int i = 0; i < 3; ++i) {
            DLInt previous = 0;
            if (configuration->GetInt(kVbiLineIds[i], &previous) != S_OK) {
                if (errorMessage) {
                    *errorMessage = QStringLiteral("%1 does not carry VBI lines into the picture (it does not take the SDK's VANC source line mapping).")
                                        .arg(deviceName);
                }
                return false;
            }
            hold->m_previous[size_t(i)] = int(previous);
        }
        for (int i = 0; i < 3; ++i) {
            const HRESULT hr = configuration->SetInt(kVbiLineIds[i], lines[size_t(i)]);
            DLInt readback = -1;
            if (FAILED(hr) || configuration->GetInt(kVbiLineIds[i], &readback) != S_OK) {
                for (int j = 0; j < i; ++j) {
                    configuration->SetInt(kVbiLineIds[j], hold->m_previous[size_t(j)]);
                }
                if (errorMessage) {
                    *errorMessage = QStringLiteral("%1 refused VBI line %2 for mapping %3 (0x%4).")
                                        .arg(deviceName).arg(lines[size_t(i)]).arg(i + 1).arg(QString::number(static_cast<uint>(hr), 16));
                }
                return false;
            }
            hold->m_lines[size_t(i)] = int(readback);
        }
        release.dismiss();   // held: the hold releases it
        hold->m_configuration = configuration;
        return true;
    }, errorMessage);
    if (!ok) {
        return {};
    }
    hold->m_device = deviceName;
    return hold;
}
