#pragma once

// AJA cards (DEVICE_INPUT_CHOICE 4) go through vrecord-aja (qt6/aja), the
// helper around AJA's NTV2 SDK: --list names the cards, --detect reads an
// input's standard, --capture sends a live Matroska stream that ffmpeg reads
// from a pipe. These read its listing and turn the window's choices (the
// values the shell takes, VrecordOptions::aja*) into its arguments - the
// same mapping as the shell's _aja_grab_input.

#include <QByteArray>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QList>
#include <QString>
#include <QStringList>

namespace Aja {

struct Card {
    QString spec;           // what --device takes: the serial number (else the index); "sim" for the simulated card
    QString name;           // the SDK's display name, e.g. "Kona5 - 0"
    QString model;
    QString serial;
    QString driver;
    bool canCapture = false;
    QStringList inputs;     // the helper's names: SDI1 .., HDMI1 .., composite, svideo, component
    QStringList audio;      // embedded, hdmi, aes, analog
    int maxChannels = 0;
};

// --list's JSON: {"helper":..,"sdk":..,"devices":[{..}, ..]}
inline QList<Card> parseList(const QByteArray& json, QString* sdk = nullptr, bool* ok = nullptr) {
    QList<Card> cards;
    const QJsonDocument document = QJsonDocument::fromJson(json);
    if (ok) {
        *ok = document.isObject();
    }
    const QJsonObject root = document.object();
    if (sdk) {
        *sdk = root.value(QStringLiteral("sdk")).toString();
    }
    const auto strings = [](const QJsonValue& value) {
        QStringList list;
        for (const QJsonValue& item : value.toArray()) {
            list << item.toString();
        }
        return list;
    };
    for (const QJsonValue& value : root.value(QStringLiteral("devices")).toArray()) {
        const QJsonObject device = value.toObject();
        Card card;
        card.spec = device.value(QStringLiteral("spec")).toString();
        card.name = device.value(QStringLiteral("name")).toString();
        card.model = device.value(QStringLiteral("model")).toString();
        card.serial = device.value(QStringLiteral("serial")).toString();
        card.driver = device.value(QStringLiteral("driver")).toString();
        card.canCapture = device.value(QStringLiteral("capture")).toBool();
        card.inputs = strings(device.value(QStringLiteral("inputs")));
        card.audio = strings(device.value(QStringLiteral("audio")));
        card.maxChannels = device.value(QStringLiteral("maxChannels")).toInt();
        if (!card.spec.isEmpty()) {
            cards << card;
        }
    }
    return cards;
}

// an input's name folded for comparing: "SDI 1" / "SDI1" -> "sdi1",
// "S-Video" / "svideo" -> "svideo"
inline QString inputKey(const QString& name) {
    QString key = name.toLower();
    key.remove(QLatin1Char(' ')).remove(QLatin1Char('-'));
    return key;
}

// the card has this video input (a choice like "SDI 2")
inline bool hasInput(const Card& card, const QString& choice) {
    for (const QString& input : card.inputs) {
        if (inputKey(input) == inputKey(choice)) {
            return true;
        }
    }
    return false;
}

// AJA_AUDIO_INPUT_CHOICE -> --audio
inline QString helperAudio(const QString& choice) {
    if (choice == QStringLiteral("Embedded")) return QStringLiteral("embedded");
    if (choice == QStringLiteral("HDMI")) return QStringLiteral("hdmi");
    if (choice == QStringLiteral("AES/EBU")) return QStringLiteral("aes");
    if (choice == QStringLiteral("Analog")) return QStringLiteral("analog");
    return QStringLiteral("auto");
}

// the card can take audio from this AJA_AUDIO_INPUT_CHOICE (Auto: always)
inline bool hasAudio(const Card& card, const QString& choice) {
    const QString source = helperAudio(choice);
    return source == QStringLiteral("auto") || card.audio.contains(source);
}

// AJA_NTSC_SETUP_CHOICE -> --setup; AJA_COMPONENT_LEVELS_CHOICE -> --component
inline QString helperSetup(const QString& choice) {
    return choice == QStringLiteral("0 IRE (Japan)") ? QStringLiteral("0") : QStringLiteral("7.5");
}
inline QString helperComponent(const QString& choice) {
    return choice == QStringLiteral("Betacam") ? QStringLiteral("beta") : QStringLiteral("smpte");
}

// the card's inputs as the window names them: "SDI 1, HDMI 1, Composite ..."
inline QString describeInputs(const QStringList& inputs) {
    QStringList names;
    for (const QString& input : inputs) {
        const QString key = inputKey(input);
        if (key == QStringLiteral("composite")) names << QStringLiteral("Composite");
        else if (key == QStringLiteral("svideo")) names << QStringLiteral("S-Video");
        else if (key == QStringLiteral("component")) names << QStringLiteral("Component");
        else if (key.startsWith(QStringLiteral("sdi"))) names << QStringLiteral("SDI %1").arg(key.mid(3));
        else if (key.startsWith(QStringLiteral("hdmi"))) names << QStringLiteral("HDMI %1").arg(key.mid(4));
        else names << input;
    }
    return names.join(QStringLiteral(", "));
}

} // namespace Aja
