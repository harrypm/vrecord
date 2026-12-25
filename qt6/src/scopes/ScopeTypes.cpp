/*
 * VrecordQt6 scopes - shared types (see ScopeTypes.h).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "ScopeTypes.h"

#include <QSettings>

#include <algorithm>
#include <cmath>

namespace Scopes {

Frame colourBars(int width, int height, int lines, double percent) {
    Frame frame;
    frame.width = width;
    frame.height = height;
    frame.lines = lines;
    frame.sourceWidth = width;
    frame.y.resize(size_t(width) * size_t(height));
    frame.cb.resize(size_t(width / 2) * size_t(height));
    frame.cr.resize(size_t(width / 2) * size_t(height));
    // bars in R'G'B' order white, yellow, cyan, green, magenta, red, blue
    static const int bars[7][3] = {{1, 1, 1}, {1, 1, 0}, {0, 1, 1}, {0, 1, 0}, {1, 0, 1}, {1, 0, 0}, {0, 0, 1}};
    for (int x = 0; x < width; ++x) {
        const int bar = std::min(6, x * 7 / width);
        const double r = percent * bars[bar][0];
        const double g = percent * bars[bar][1];
        const double b = percent * bars[bar][2];
        // Rec. 601: Y' 0-1, Pb / Pr -0.5-0.5, 10-bit studio range
        const double yv = 0.299 * r + 0.587 * g + 0.114 * b;
        const double pb = (b - yv) / 1.772;
        const double pr = (r - yv) / 1.402;
        const auto code = [](double v) { return uint16_t(std::clamp(std::lround(v), 0L, 1023L)); };
        const uint16_t y10 = code(64.0 + 876.0 * yv);
        const uint16_t cb10 = code(512.0 + 896.0 * pb);
        const uint16_t cr10 = code(512.0 + 896.0 * pr);
        for (int line = 0; line < height; ++line) {
            frame.y[size_t(line) * size_t(width) + size_t(x)] = y10;
            if ((x & 1) == 0) {
                frame.cb[size_t(line) * size_t(width / 2) + size_t(x / 2)] = cb10;
                frame.cr[size_t(line) * size_t(width / 2) + size_t(x / 2)] = cr10;
            }
        }
    }
    return frame;
}

QString typeName(Type type) {
    switch (type) {
    case Type::Waveform:
        return QStringLiteral("Waveform monitor");
    case Type::Vectorscope:
        return QStringLiteral("Vectorscope");
    case Type::RgbParade:
        return QStringLiteral("RGB parade");
    case Type::Video:
        return QStringLiteral("Video");
    }
    return QString();
}

QString typeKey(Type type) {
    switch (type) {
    case Type::Waveform:
        return QStringLiteral("waveform");
    case Type::Vectorscope:
        return QStringLiteral("vectorscope");
    case Type::RgbParade:
        return QStringLiteral("parade");
    case Type::Video:
        return QStringLiteral("video");
    }
    return QString();
}

bool typeFromKey(const QString& key, Type* type) {
    for (int i = 0; i < kTypeCount; ++i) {
        if (typeKey(Type(i)).compare(key.trimmed(), Qt::CaseInsensitive) == 0) {
            *type = Type(i);
            return true;
        }
    }
    return false;
}

Type groupDefaultType(int place) {
    switch (place) {
    case 2:
        return Type::Vectorscope;
    case 3:
        return Type::RgbParade;
    case 4:
        return Type::Video;
    default:
        return Type::Waveform;
    }
}

QStringList typeNames() {
    QStringList names;
    for (int i = 0; i < kTypeCount; ++i) {
        names << typeName(Type(i));
    }
    return names;
}

void Settings::load(const QString& group) {
    QSettings s;
    s.beginGroup(group);
    type = Type(std::clamp(s.value(QStringLiteral("type"), int(type)).toInt(), 0, kTypeCount - 1));
    wfmGain = std::clamp(s.value(QStringLiteral("wfmGain"), wfmGain).toDouble(), 0.1, 10.0);
    wfmPhosphor = s.value(QStringLiteral("wfmPhosphor"), wfmPhosphor).toBool();
    wfmMillivolts = s.value(QStringLiteral("wfmMillivolts"), wfmMillivolts).toBool();
    wfmWholeLine = s.value(QStringLiteral("wfmWholeLine"), wfmWholeLine).toBool();
    vecGraticule = std::clamp(s.value(QStringLiteral("vecGraticule"), vecGraticule).toInt(), 0, 3);
    vecDefocus = s.value(QStringLiteral("vecDefocus"), vecDefocus).toBool();
    vecBlend = s.value(QStringLiteral("vecBlend"), vecBlend).toBool();
    vecMultiColour = s.value(QStringLiteral("vecMultiColour"), vecMultiColour).toBool();
    vecField = std::clamp(s.value(QStringLiteral("vecField"), vecField).toInt(), 0, 2);
    vecDensity = s.value(QStringLiteral("vecDensity"), vecDensity).toBool();
    vecIntensity = std::clamp(s.value(QStringLiteral("vecIntensity"), vecIntensity).toInt(), 1, 10);
    vecFullArea = s.value(QStringLiteral("vecFullArea"), vecFullArea).toBool();
    paradeChannel = std::clamp(s.value(QStringLiteral("paradeChannel"), paradeChannel).toInt(), 0, 4);
    parade10bit = s.value(QStringLiteral("parade10bit"), parade10bit).toBool();
    paradeFullArea = s.value(QStringLiteral("paradeFullArea"), paradeFullArea).toBool();
    videoField = std::clamp(s.value(QStringLiteral("videoField"), videoField).toInt(), 0, 2);
    s.endGroup();
}

namespace {
// a setting's choices by name (index = the stored value)
struct Choice {
    const char* name;
    QStringList values;
};
const QList<Choice>& choices() {
    static const QList<Choice> list{
        {"type", {QStringLiteral("waveform"), QStringLiteral("vectorscope"), QStringLiteral("parade"), QStringLiteral("video")}},
        {"wfmRange", {QStringLiteral("active"), QStringLiteral("whole")}},
        {"wfmUnits", {QStringLiteral("ire"), QStringLiteral("mv")}},
        {"vecGraticule", {QStringLiteral("none"), QStringLiteral("75"), QStringLiteral("100"), QStringLiteral("both")}},
        {"vecMode", {QStringLiteral("point"), QStringLiteral("density")}},
        {"vecField", {QStringLiteral("all"), QStringLiteral("1"), QStringLiteral("2")}},
        {"vecArea", {QStringLiteral("active"), QStringLiteral("full")}},
        {"paradeChannel", {QStringLiteral("rgb"), QStringLiteral("r"), QStringLiteral("g"), QStringLiteral("b"), QStringLiteral("w")}},
        {"paradeRange", {QStringLiteral("8"), QStringLiteral("10")}},
        {"paradeArea", {QStringLiteral("active"), QStringLiteral("full")}},
        {"videoField", {QStringLiteral("all"), QStringLiteral("1"), QStringLiteral("2")}},
    };
    return list;
}
bool parseBool(const QString& value, bool* out) {
    const QString v = value.trimmed().toLower();
    if (v == QStringLiteral("1") || v == QStringLiteral("on") || v == QStringLiteral("true") || v == QStringLiteral("yes")) {
        *out = true;
        return true;
    }
    if (v == QStringLiteral("0") || v == QStringLiteral("off") || v == QStringLiteral("false") || v == QStringLiteral("no")) {
        *out = false;
        return true;
    }
    return false;
}
}  // namespace

QStringList Settings::describe() const {
    const auto choice = [](const char* name, int index) {
        for (const Choice& c : choices()) {
            if (qstrcmp(c.name, name) == 0) {
                return QStringLiteral("%1=%2  (%3)").arg(QString::fromLatin1(name), c.values.value(index), c.values.join(QStringLiteral(" / ")));
            }
        }
        return QString();
    };
    const auto flag = [](const char* name, bool on) { return QStringLiteral("%1=%2  (on / off)").arg(QString::fromLatin1(name), on ? QStringLiteral("on") : QStringLiteral("off")); };
    return {choice("type", int(type)),
            choice("wfmRange", wfmWholeLine ? 1 : 0),
            choice("wfmUnits", wfmMillivolts ? 1 : 0),
            flag("wfmPhosphor", wfmPhosphor),
            QStringLiteral("wfmGain=%1  (0.1 - 10)").arg(wfmGain, 0, 'f', 1),
            choice("vecGraticule", vecGraticule),
            choice("vecMode", vecDensity ? 1 : 0),
            choice("vecField", vecField),
            choice("vecArea", vecFullArea ? 1 : 0),
            flag("vecDefocus", vecDefocus),
            flag("vecBlend", vecBlend),
            flag("vecMultiColour", vecMultiColour),
            QStringLiteral("vecIntensity=%1  (1 - 10)").arg(vecIntensity),
            choice("paradeChannel", paradeChannel),
            choice("paradeRange", parade10bit ? 1 : 0),
            choice("paradeArea", paradeFullArea ? 1 : 0),
            choice("videoField", videoField)};
}

bool Settings::set(const QString& name, const QString& value, QString* error) {
    const QString v = value.trimmed().toLower();
    for (const Choice& c : choices()) {
        if (name.compare(QString::fromLatin1(c.name), Qt::CaseInsensitive) != 0) {
            continue;
        }
        int index = c.values.indexOf(v);
        if (index < 0 && c.values.size() > 1) {
            // also by the window's label ("75% bars", "Density plot", "10-bit" ...)
            for (int i = 0; i < c.values.size() && index < 0; ++i) {
                if (v.startsWith(c.values.at(i))) {
                    index = i;
                }
            }
        }
        if (index < 0) {
            *error = QStringLiteral("%1: one of %2 (got \"%3\")").arg(name, c.values.join(QStringLiteral(" / ")), value);
            return false;
        }
        const QString key = QString::fromLatin1(c.name);
        if (key == QStringLiteral("type")) type = Type(index);
        else if (key == QStringLiteral("wfmRange")) wfmWholeLine = index == 1;
        else if (key == QStringLiteral("wfmUnits")) wfmMillivolts = index == 1;
        else if (key == QStringLiteral("vecGraticule")) vecGraticule = index;
        else if (key == QStringLiteral("vecMode")) vecDensity = index == 1;
        else if (key == QStringLiteral("vecField")) vecField = index;
        else if (key == QStringLiteral("vecArea")) vecFullArea = index == 1;
        else if (key == QStringLiteral("paradeChannel")) paradeChannel = index;
        else if (key == QStringLiteral("paradeRange")) parade10bit = index == 1;
        else if (key == QStringLiteral("paradeArea")) paradeFullArea = index == 1;
        else if (key == QStringLiteral("videoField")) videoField = index;
        return true;
    }
    bool on = false;
    const struct { const char* name; bool* target; } flags[] = {
        {"wfmPhosphor", &wfmPhosphor}, {"vecDefocus", &vecDefocus}, {"vecBlend", &vecBlend}, {"vecMultiColour", &vecMultiColour}};
    for (const auto& f : flags) {
        if (name.compare(QString::fromLatin1(f.name), Qt::CaseInsensitive) == 0) {
            if (!parseBool(v, &on)) {
                *error = QStringLiteral("%1: on or off (got \"%2\")").arg(name, value);
                return false;
            }
            *f.target = on;
            return true;
        }
    }
    bool ok = false;
    if (name.compare(QStringLiteral("wfmGain"), Qt::CaseInsensitive) == 0) {
        const double gain = v.toDouble(&ok);
        if (!ok || gain < 0.1 || gain > 10.0) {
            *error = QStringLiteral("wfmGain: 0.1 - 10 (got \"%1\")").arg(value);
            return false;
        }
        wfmGain = gain;
        return true;
    }
    if (name.compare(QStringLiteral("vecIntensity"), Qt::CaseInsensitive) == 0) {
        const int intensity = v.toInt(&ok);
        if (!ok || intensity < 1 || intensity > 10) {
            *error = QStringLiteral("vecIntensity: 1 - 10 (got \"%1\")").arg(value);
            return false;
        }
        vecIntensity = intensity;
        return true;
    }
    *error = QStringLiteral("no scope setting \"%1\"").arg(name);
    return false;
}

void Settings::save(const QString& group) const {
    QSettings s;
    s.beginGroup(group);
    s.setValue(QStringLiteral("type"), int(type));
    s.setValue(QStringLiteral("wfmGain"), wfmGain);
    s.setValue(QStringLiteral("wfmPhosphor"), wfmPhosphor);
    s.setValue(QStringLiteral("wfmMillivolts"), wfmMillivolts);
    s.setValue(QStringLiteral("wfmWholeLine"), wfmWholeLine);
    s.setValue(QStringLiteral("vecGraticule"), vecGraticule);
    s.setValue(QStringLiteral("vecDefocus"), vecDefocus);
    s.setValue(QStringLiteral("vecBlend"), vecBlend);
    s.setValue(QStringLiteral("vecMultiColour"), vecMultiColour);
    s.setValue(QStringLiteral("vecField"), vecField);
    s.setValue(QStringLiteral("vecDensity"), vecDensity);
    s.setValue(QStringLiteral("vecIntensity"), vecIntensity);
    s.setValue(QStringLiteral("vecFullArea"), vecFullArea);
    s.setValue(QStringLiteral("paradeChannel"), paradeChannel);
    s.setValue(QStringLiteral("parade10bit"), parade10bit);
    s.setValue(QStringLiteral("paradeFullArea"), paradeFullArea);
    s.setValue(QStringLiteral("videoField"), videoField);
    s.endGroup();
}

}  // namespace Scopes
