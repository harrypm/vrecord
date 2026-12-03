#include "UvcControls.h"

#include <QCheckBox>
#include <QComboBox>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QSettings>
#include <QSignalBlocker>
#include <QSlider>
#include <QSpinBox>
#include <QTimer>
#include <QVBoxLayout>

#ifdef Q_OS_LINUX
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <linux/videodev2.h>
#include <sys/ioctl.h>
#include <unistd.h>

namespace {
int xioctl(int fd, unsigned long request, void* arg) {
    int r;
    do {
        r = ::ioctl(fd, request, arg);
    } while (r < 0 && errno == EINTR);
    return r;
}

QString fromV4l2(const __u8* text, size_t size) {
    return QString::fromUtf8(reinterpret_cast<const char*>(text), int(strnlen(reinterpret_cast<const char*>(text), size)));
}
}  // namespace
#endif

// the device, open for one operation: opened here unless an operation is
// already under way, and closed when it ends - the panel never holds the
// driver between operations, so it can be unloaded or unplugged at any time
struct UvcControls::Use {
    UvcControls* c;
    bool opened = false;
    bool ok = false;
    explicit Use(UvcControls* controls) : c(controls) {
#ifdef Q_OS_LINUX
        if (c->m_fd >= 0) {
            ok = true;
            return;
        }
        if (c->m_device.isEmpty()) {
            return;
        }
        c->m_fd = ::open(c->m_device.toLocal8Bit().constData(), O_RDWR | O_NONBLOCK | O_CLOEXEC);
        ok = opened = c->m_fd >= 0;
#endif
    }
    ~Use() {
#ifdef Q_OS_LINUX
        if (opened && c->m_fd >= 0) {
            ::close(c->m_fd);
            c->m_fd = -1;
        }
#endif
    }
    Use(const Use&) = delete;
    Use& operator=(const Use&) = delete;
};

UvcControls::UvcControls(QWidget* parent) : QGroupBox(QStringLiteral("Device controls"), parent) {
    auto* root = new QVBoxLayout(this);
    auto* top = new QHBoxLayout();
    m_inputCombo = new QComboBox(this);
    m_inputCombo->setToolTip(QStringLiteral("The device's input connector (for example Composite or S-Video)."));
    m_standardCombo = new QComboBox(this);
    m_standardCombo->setToolTip(QStringLiteral("The analog video standard. Devices that detect it follow the source on their own;\n"
                                               "a change of line count (PAL <-> NTSC) needs the preview stopped."));
    m_resetButton = new QPushButton(QStringLiteral("Defaults"), this);
    m_resetButton->setProperty("cliAction", QStringLiteral("uvc-reset"));
    m_resetButton->setToolTip(QStringLiteral("Set every control back to the device's default."));
    top->addWidget(new QLabel(QStringLiteral("Input"), this));
    top->addWidget(m_inputCombo, 1);
    top->addWidget(new QLabel(QStringLiteral("Standard"), this));
    top->addWidget(m_standardCombo, 1);
    top->addWidget(m_resetButton);
    root->addLayout(top);
    m_status = new QLabel(this);
    m_status->setTextFormat(Qt::RichText);
    root->addWidget(m_status);
    m_body = new QWidget(this);
    m_grid = new QGridLayout(m_body);
    m_grid->setContentsMargins(0, 0, 0, 0);
    m_grid->setColumnStretch(1, 1);
    root->addWidget(m_body);

    m_timer = new QTimer(this);
    m_timer->setInterval(1000);
    connect(m_timer, &QTimer::timeout, this, [this] {
        if (!m_present) {
            tryReconnect();
            return;
        }
        Use use(this);
        if (!use.ok) {
            deviceGone();
            return;
        }
        refreshStatus();
        refreshValues();
    });
    connect(m_resetButton, &QPushButton::clicked, this, &UvcControls::resetDefaults);
    m_signalTimer = new QTimer(this);
    m_signalTimer->setInterval(500);
    connect(m_signalTimer, &QTimer::timeout, this, &UvcControls::watchStandard);

#ifdef Q_OS_LINUX
    connect(m_inputCombo, qOverload<int>(&QComboBox::activated), this, [this](int index) {
        if (!m_present || m_updating) {
            return;
        }
        Use use(this);
        if (!use.ok) {
            deviceGone();
            return;
        }
        int input = m_inputCombo->itemData(index).toInt();
        if (xioctl(m_fd, VIDIOC_S_INPUT, &input) < 0) {
            emit message(QStringLiteral("UVC input %1: %2").arg(m_inputCombo->itemText(index), QString::fromLocal8Bit(strerror(errno))));
        } else {
            QSettings().setValue(settingsGroup() + QStringLiteral("/input"), input);
            emit message(QStringLiteral("UVC input: %1").arg(m_inputCombo->itemText(index)));
        }
        rebuild();   // the standards and controls can differ per input
    });
    connect(m_standardCombo, qOverload<int>(&QComboBox::activated), this, [this](int index) {
        if (!m_present || m_updating) {
            return;
        }
        Use use(this);
        if (!use.ok) {
            deviceGone();
            return;
        }
        v4l2_std_id std = m_standardCombo->itemData(index).toULongLong();
        if (xioctl(m_fd, VIDIOC_S_STD, &std) < 0) {
            const QString why = errno == EBUSY ? QStringLiteral("stop the preview or recording first (the picture size changes)")
                                               : QString::fromLocal8Bit(strerror(errno));
            emit message(QStringLiteral("UVC standard %1: %2").arg(m_standardCombo->itemText(index), why));
        } else {
            emit message(QStringLiteral("UVC standard: %1").arg(m_standardCombo->itemText(index)));
            // a switch to this family later takes the same standard
            const QString family = (std & V4L2_STD_525_60) && !(std & V4L2_STD_625_50) ? QStringLiteral("std525")
                                 : (std & V4L2_STD_625_50) && !(std & V4L2_STD_525_60) ? QStringLiteral("std625") : QString();
            if (!family.isEmpty()) {
                QSettings().setValue(settingsGroup() + QLatin1Char('/') + family, QVariant::fromValue<qulonglong>(std));
            }
        }
        refreshStatus();
    });
#endif
    setDevice(QString());
}

UvcControls::~UvcControls() {
    closeDevice();
}

void UvcControls::showEvent(QShowEvent* event) {
    QGroupBox::showEvent(event);
    if (!m_device.isEmpty()) {
        if (m_present) {
            Use use(this);
            refreshStatus();
            refreshValues();
        }
        m_timer->start();   // also watches for a disconnected device to return
    }
}

void UvcControls::hideEvent(QHideEvent* event) {
    m_timer->stop();
    QGroupBox::hideEvent(event);
}

void UvcControls::closeDevice() {
    m_timer->stop();
    m_signalTimer->stop();
#ifdef Q_OS_LINUX
    if (m_fd >= 0) {
        ::close(m_fd);
    }
#endif
    m_fd = -1;
}

QString UvcControls::settingsGroup() const {
    QString key = m_card.isEmpty() ? m_device : m_card;
    key.replace(QLatin1Char('/'), QLatin1Char('_'));
    return QStringLiteral("uvc-controls/%1").arg(key);
}

void UvcControls::setDevice(const QString& device) {
    if (device == m_device && m_present) {
        Use use(this);
        refreshStatus();
        refreshValues();
        return;
    }
    closeDevice();
    m_device = device;
    m_card.clear();
    m_present = false;
#ifdef Q_OS_LINUX
    if (!device.isEmpty()) {
        Use use(this);
        if (!use.ok) {
            emit message(QStringLiteral("UVC controls: cannot open %1: %2").arg(device, QString::fromLocal8Bit(strerror(errno))));
        } else {
            v4l2_capability cap{};
            if (xioctl(m_fd, VIDIOC_QUERYCAP, &cap) == 0) {
                m_card = fromV4l2(cap.card, sizeof(cap.card));
            }
            m_present = true;
        }
    }
#endif
    rebuild();
    if (m_present) {
        applySaved();
    }
    if (isVisible() && !m_device.isEmpty()) {
        m_timer->start();
    }
    m_pendingLines = 0;
    m_reportedLines = 0;
    m_knownLines = 0;
    if (!m_device.isEmpty()) {
        m_signalTimer->start();
    }
}

// a disconnected device back (driver reloaded, stick plugged in again): the
// same card at the same node gets its controls and saved values back
void UvcControls::tryReconnect() {
#ifdef Q_OS_LINUX
    Use use(this);
    if (!use.ok) {
        return;
    }
    v4l2_capability cap{};
    if (xioctl(m_fd, VIDIOC_QUERYCAP, &cap) < 0) {
        return;
    }
    const QString card = fromV4l2(cap.card, sizeof(cap.card));
    if (!m_card.isEmpty() && card != m_card) {
        return;   // another device took the node: wait for a device list refresh
    }
    m_card = card;
    m_present = true;
    emit message(QStringLiteral("UVC %1: device back").arg(m_card));
    rebuild();
    applySaved();
#endif
}

void UvcControls::clearBody() {
    m_controls.clear();
    while (QLayoutItem* item = m_grid->takeAt(0)) {
        delete item->widget();
        delete item;
    }
}

void UvcControls::rebuild() {
    clearBody();
    m_updating = true;
    {
        QSignalBlocker blockInput(m_inputCombo);
        QSignalBlocker blockStd(m_standardCombo);
        m_inputCombo->clear();
        m_standardCombo->clear();
    }
    m_inputCombo->setEnabled(false);
    m_standardCombo->setEnabled(false);
    m_resetButton->setEnabled(false);
    bool open = m_present;
#ifdef Q_OS_LINUX
    Use use(this);   // one open for the whole rebuild
    open = open && use.ok;
#endif
    if (!open) {
        m_present = false;
#ifdef Q_OS_LINUX
        m_status->setText(m_device.isEmpty() ? QStringLiteral("Choose a video device to see its controls.")
                                             : QStringLiteral("<span style='color:#e0a030'>&#9679; Device not available</span> - "
                                                              "unplugged, or its driver is being reloaded. Waiting for it to come back."));
#else
        m_status->setText(QStringLiteral("Device controls are available for V4L2 devices on Linux."));
#endif
        m_updating = false;
        return;
    }
#ifdef Q_OS_LINUX
    // inputs
    {
        QSignalBlocker block(m_inputCombo);
        v4l2_input in{};
        for (in.index = 0; xioctl(m_fd, VIDIOC_ENUMINPUT, &in) == 0; ++in.index) {
            m_inputCombo->addItem(fromV4l2(in.name, sizeof(in.name)), int(in.index));
        }
        int current = 0;
        if (xioctl(m_fd, VIDIOC_G_INPUT, &current) == 0) {
            m_inputCombo->setCurrentIndex(qMax(0, m_inputCombo->findData(current)));
        }
        m_inputCombo->setEnabled(m_inputCombo->count() > 1);
    }
    // standards (analog devices only)
    {
        QSignalBlocker block(m_standardCombo);
        v4l2_standard standard{};
        for (standard.index = 0; xioctl(m_fd, VIDIOC_ENUMSTD, &standard) == 0; ++standard.index) {
            m_standardCombo->addItem(fromV4l2(standard.name, sizeof(standard.name)), QVariant::fromValue<qulonglong>(standard.id));
        }
        m_standardCombo->setEnabled(m_standardCombo->count() > 0);
        if (m_standardCombo->count() == 0) {
            m_standardCombo->addItem(QStringLiteral("(digital)"));
        }
    }
    // controls, in the driver's order; a class starts a heading
    v4l2_queryctrl query{};
    query.id = V4L2_CTRL_FLAG_NEXT_CTRL;
    while (xioctl(m_fd, VIDIOC_QUERYCTRL, &query) == 0) {
        const quint32 id = query.id;
        query.id |= V4L2_CTRL_FLAG_NEXT_CTRL;
        if (query.flags & V4L2_CTRL_FLAG_DISABLED) {
            continue;
        }
        Control control;
        control.id = id;
        control.type = int(query.type);
        control.name = fromV4l2(query.name, sizeof(query.name));
        control.minimum = query.minimum;
        control.maximum = query.maximum;
        control.step = qMax(1, query.step);
        control.defaultValue = query.default_value;
        control.readOnly = query.flags & (V4L2_CTRL_FLAG_READ_ONLY | V4L2_CTRL_FLAG_GRABBED);
        QList<QPair<int, QString>> menu;
        if (query.type == V4L2_CTRL_TYPE_MENU || query.type == V4L2_CTRL_TYPE_INTEGER_MENU) {
            for (int i = query.minimum; i <= query.maximum; ++i) {
                v4l2_querymenu item{};
                item.id = id;
                item.index = __u32(i);
                if (xioctl(m_fd, VIDIOC_QUERYMENU, &item) == 0) {
                    menu.append({i, query.type == V4L2_CTRL_TYPE_MENU ? fromV4l2(item.name, sizeof(item.name))
                                                                      : QString::number(qlonglong(item.value))});
                }
            }
        }
        addControl(control, menu);
    }
    m_resetButton->setEnabled(!m_controls.isEmpty());
#endif
    m_updating = false;
    refreshValues();
    refreshStatus();
}

void UvcControls::addControl(Control control, const QList<QPair<int, QString>>& menu) {
    const int row = m_grid->rowCount();
#ifdef Q_OS_LINUX
    const quint32 id = control.id;
    switch (control.type) {
    case V4L2_CTRL_TYPE_CTRL_CLASS: {
        auto* heading = new QLabel(QStringLiteral("<b>%1</b>").arg(control.name.toHtmlEscaped()), m_body);
        m_grid->addWidget(heading, row, 0, 1, 3);
        return;   // not a control to keep
    }
    case V4L2_CTRL_TYPE_INTEGER: {
        auto* slider = new QSlider(Qt::Horizontal, m_body);
        auto* spin = new QSpinBox(m_body);
        for (QWidget* w : {static_cast<QWidget*>(slider), static_cast<QWidget*>(spin)}) {
            w->setToolTip(QStringLiteral("%1: %2 .. %3, default %4").arg(control.name).arg(control.minimum).arg(control.maximum).arg(control.defaultValue));
        }
        slider->setRange(control.minimum, control.maximum);
        slider->setSingleStep(control.step);
        slider->setPageStep(qMax(control.step, (control.maximum - control.minimum) / 16));
        spin->setRange(control.minimum, control.maximum);
        spin->setSingleStep(control.step);
        connect(slider, &QSlider::valueChanged, spin, &QSpinBox::setValue);
        connect(spin, qOverload<int>(&QSpinBox::valueChanged), slider, &QSlider::setValue);
        connect(spin, qOverload<int>(&QSpinBox::valueChanged), this, [this, id](int value) {
            if (!m_updating) {
                setControl(id, value, true);
            }
        });
        m_grid->addWidget(slider, row, 1);
        m_grid->addWidget(spin, row, 2);
        control.widgets = {slider, spin};
        break;
    }
    case V4L2_CTRL_TYPE_BOOLEAN: {
        auto* check = new QCheckBox(m_body);
        connect(check, &QCheckBox::toggled, this, [this, id](bool on) {
            if (!m_updating) {
                setControl(id, on ? 1 : 0, true);
            }
        });
        m_grid->addWidget(check, row, 1);
        control.widgets = {check};
        break;
    }
    case V4L2_CTRL_TYPE_MENU:
    case V4L2_CTRL_TYPE_INTEGER_MENU: {
        auto* combo = new QComboBox(m_body);
        for (const auto& item : menu) {
            combo->addItem(item.second, item.first);
        }
        connect(combo, qOverload<int>(&QComboBox::activated), this, [this, id, combo](int index) {
            if (!m_updating) {
                setControl(id, combo->itemData(index).toInt(), true);
            }
        });
        m_grid->addWidget(combo, row, 1, 1, 2);
        control.widgets = {combo};
        break;
    }
    case V4L2_CTRL_TYPE_BUTTON: {
        auto* button = new QPushButton(control.name, m_body);
        connect(button, &QPushButton::clicked, this, [this, id] { setControl(id, 0, false); });
        m_grid->addWidget(button, row, 1);
        control.widgets = {button};
        break;
    }
    default:
        return;   // 64-bit, string and compound controls: not shown
    }
    control.label = new QLabel(control.name, m_body);
    m_grid->addWidget(control.label, row, 0);
    m_controls.append(control);
#else
    Q_UNUSED(control)
    Q_UNUSED(menu)
    Q_UNUSED(row)
#endif
}

void UvcControls::setControl(quint32 id, int value, bool remember) {
#ifdef Q_OS_LINUX
    if (!m_present) {
        return;
    }
    Use use(this);
    if (!use.ok) {
        deviceGone();
        return;
    }
    v4l2_control c{};
    c.id = id;
    c.value = value;
    if (xioctl(m_fd, VIDIOC_S_CTRL, &c) < 0) {
        if (errno == ENODEV) {
            deviceGone();
            return;
        }
        for (const Control& control : m_controls) {
            if (control.id == id) {
                emit message(QStringLiteral("UVC %1 = %2: %3").arg(control.name).arg(value).arg(QString::fromLocal8Bit(strerror(errno))));
            }
        }
    } else if (remember) {
        QSettings().setValue(QStringLiteral("%1/%2").arg(settingsGroup()).arg(id), value);
    }
    // other controls can follow (an auto mode greys out its manual value)
    refreshValues();
#else
    Q_UNUSED(id)
    Q_UNUSED(value)
    Q_UNUSED(remember)
#endif
}

// the device's current values and flags into the widgets
void UvcControls::refreshValues() {
#ifdef Q_OS_LINUX
    if (!m_present) {
        return;
    }
    Use use(this);
    if (!use.ok) {
        deviceGone();
        return;
    }
    m_updating = true;
    for (const Control& control : m_controls) {
        v4l2_queryctrl query{};
        query.id = control.id;
        const bool queried = xioctl(m_fd, VIDIOC_QUERYCTRL, &query) == 0;
        const bool inactive = queried && (query.flags & V4L2_CTRL_FLAG_INACTIVE);
        const bool enabled = !control.readOnly && !inactive;
        if (control.label) {
            control.label->setEnabled(!inactive);
        }
        if (control.type == V4L2_CTRL_TYPE_BUTTON) {
            for (QWidget* w : control.widgets) {
                w->setEnabled(enabled);
            }
            continue;
        }
        v4l2_control c{};
        c.id = control.id;
        const bool read = xioctl(m_fd, VIDIOC_G_CTRL, &c) == 0;
        for (QWidget* w : control.widgets) {
            w->setEnabled(enabled && read);
            if (!read) {
                continue;
            }
            if (auto* slider = qobject_cast<QSlider*>(w)) {
                if (!slider->isSliderDown()) {
                    slider->setValue(c.value);
                }
            } else if (auto* spin = qobject_cast<QSpinBox*>(w)) {
                if (!spin->hasFocus()) {
                    spin->setValue(c.value);
                }
            } else if (auto* check = qobject_cast<QCheckBox*>(w)) {
                check->setChecked(c.value != 0);
            } else if (auto* combo = qobject_cast<QComboBox*>(w)) {
                combo->setCurrentIndex(qMax(0, combo->findData(c.value)));
            }
        }
    }
    m_updating = false;
#endif
}

// signal status of the current input, and the standard in use
void UvcControls::refreshStatus() {
#ifdef Q_OS_LINUX
    if (!m_present) {
        return;
    }
    Use use(this);
    if (!use.ok) {
        deviceGone();
        return;
    }
    int current = 0;
    if (xioctl(m_fd, VIDIOC_G_INPUT, &current) < 0) {
        if (errno == ENODEV) {
            deviceGone();
            return;
        }
        m_status->setText(QStringLiteral("Signal: not reported by this device"));
        return;
    }
    v4l2_input in{};
    in.index = __u32(current);
    if (xioctl(m_fd, VIDIOC_ENUMINPUT, &in) < 0) {
        m_status->setText(QString());
        return;
    }
    QString signal;
    if (in.status & (V4L2_IN_ST_NO_POWER | V4L2_IN_ST_NO_SIGNAL)) {
        signal = QStringLiteral("<span style='color:#e05050'>&#9679; No signal</span> on %1 - check the cable, the input and that the source is playing");
    } else if (in.status & (V4L2_IN_ST_NO_H_LOCK | V4L2_IN_ST_NO_V_LOCK | V4L2_IN_ST_NO_SYNC)) {
        signal = QStringLiteral("<span style='color:#e0a030'>&#9679; Signal, not locked</span> on %1");
    } else if (in.status & V4L2_IN_ST_NO_COLOR) {
        signal = QStringLiteral("<span style='color:#e0a030'>&#9679; Locked, no colour</span> on %1");
    } else {
        signal = QStringLiteral("<span style='color:#40b040'>&#9679; Signal locked</span> on %1");
    }
    signal = signal.arg(fromV4l2(in.name, sizeof(in.name)).toHtmlEscaped());
    v4l2_std_id std = 0;
    if ((in.capabilities & V4L2_IN_CAP_STD) && xioctl(m_fd, VIDIOC_G_STD, &std) == 0) {
        QSignalBlocker block(m_standardCombo);
        // the exact entry, else the narrowest one that contains it (a
        // driver set to PAL-B is listed as PAL-BG, not as PAL)
        int match = -1;
        int matchBits = 65;
        for (int i = 0; i < m_standardCombo->count(); ++i) {
            const v4l2_std_id id = m_standardCombo->itemData(i).toULongLong();
            const int bits = __builtin_popcountll(id);
            if (id && (id & std) == std && bits < matchBits) {
                match = i;
                matchBits = bits;
            }
        }
        if (match >= 0) {
            m_standardCombo->setCurrentIndex(match);
            signal += QStringLiteral(" &middot; %1").arg(m_standardCombo->itemText(match).toHtmlEscaped());
        }
    }
    m_status->setText(signal);
    if (m_inputCombo->currentData().toInt() != current) {
        QSignalBlocker block(m_inputCombo);
        m_inputCombo->setCurrentIndex(qMax(0, m_inputCombo->findData(current)));
    }
#endif
}

// the values saved for this device (and its input), as OBS keeps them per source
void UvcControls::applySaved() {
#ifdef Q_OS_LINUX
    Use use(this);
    if (!m_present || !use.ok) {
        return;
    }
    QSettings settings;
    settings.beginGroup(settingsGroup());
    const QVariant input = settings.value(QStringLiteral("input"));
    bool changed = false;
    if (input.isValid() && m_inputCombo->findData(input.toInt()) >= 0) {
        int current = -1;
        xioctl(m_fd, VIDIOC_G_INPUT, &current);
        int wanted = input.toInt();
        if (current != wanted && xioctl(m_fd, VIDIOC_S_INPUT, &wanted) == 0) {
            changed = true;
        }
    }
    for (const Control& control : m_controls) {
        const QVariant value = settings.value(QString::number(control.id));
        if (!value.isValid() || control.readOnly || control.type == V4L2_CTRL_TYPE_BUTTON) {
            continue;
        }
        v4l2_control c{};
        c.id = control.id;
        if (xioctl(m_fd, VIDIOC_G_CTRL, &c) == 0 && c.value != value.toInt()) {
            c.value = value.toInt();
            xioctl(m_fd, VIDIOC_S_CTRL, &c);
            changed = true;
        }
    }
    settings.endGroup();
    if (changed) {
        emit message(QStringLiteral("UVC %1: saved device settings applied").arg(m_card.isEmpty() ? m_device : m_card));
        rebuild();
    }
#endif
}

void UvcControls::resetDefaults() {
#ifdef Q_OS_LINUX
    Use use(this);
    if (!m_present || !use.ok) {
        return;
    }
    QSettings settings;
    for (const Control& control : m_controls) {
        if (control.readOnly || control.type == V4L2_CTRL_TYPE_BUTTON) {
            continue;
        }
        v4l2_control c{};
        c.id = control.id;
        c.value = control.defaultValue;
        xioctl(m_fd, VIDIOC_S_CTRL, &c);
        settings.remove(QStringLiteral("%1/%2").arg(settingsGroup()).arg(control.id));
    }
    emit message(QStringLiteral("UVC %1: controls set to defaults").arg(m_card.isEmpty() ? m_device : m_card));
    refreshValues();
#endif
}

// the device went away: let go of it at once (so its driver can unload),
// show it disconnected and keep watching for it (tryReconnect)
void UvcControls::deviceGone() {
    if (!m_present) {
        return;
    }
    m_present = false;
    closeDevice();
    emit message(QStringLiteral("UVC %1: device disconnected - waiting for it to come back").arg(m_card.isEmpty() ? m_device : m_card));
    rebuild();
    if (isVisible()) {
        m_timer->start();
    }
}

#ifdef Q_OS_LINUX
namespace {
// 525 / 625 for a standard set that is one or the other, else 0
int linesOf(v4l2_std_id std) {
    const bool is525 = std & V4L2_STD_525_60;
    const bool is625 = std & V4L2_STD_625_50;
    return is525 == is625 ? 0 : (is525 ? 525 : 625);
}
}  // namespace
#endif

int UvcControls::detectedLines() {
#ifdef Q_OS_LINUX
    Use use(this);
    if (!m_present || !use.ok) {
        return 0;
    }
    int current = 0;
    v4l2_input in{};
    if (xioctl(m_fd, VIDIOC_G_INPUT, &current) < 0) {
        return 0;
    }
    in.index = __u32(current);
    if (xioctl(m_fd, VIDIOC_ENUMINPUT, &in) < 0 || !(in.capabilities & V4L2_IN_CAP_STD)
        || (in.status & (V4L2_IN_ST_NO_POWER | V4L2_IN_ST_NO_SIGNAL | V4L2_IN_ST_NO_H_LOCK | V4L2_IN_ST_NO_SYNC))) {
        return 0;
    }
    v4l2_std_id std = 0;
    if (xioctl(m_fd, VIDIOC_QUERYSTD, &std) < 0) {
        return 0;
    }
    return linesOf(std);
#else
    return 0;
#endif
}

int UvcControls::currentLines() {
#ifdef Q_OS_LINUX
    Use use(this);
    v4l2_std_id std = 0;
    if (!m_present || !use.ok || xioctl(m_fd, VIDIOC_G_STD, &std) < 0) {
        return 0;
    }
    return linesOf(std);
#else
    return 0;
#endif
}

bool UvcControls::switchStandard(int lines, QString* errorMessage) {
#ifdef Q_OS_LINUX
    Use use(this);
    if (!m_present || !use.ok) {
        if (errorMessage) {
            *errorMessage = QStringLiteral("the device is not available");
        }
        return false;
    }
    // the standard chosen for this family before, else what the input
    // carries narrowed to its main system (NTSC-M / PAL / SECAM)
    v4l2_std_id std = QSettings().value(settingsGroup() + (lines == 525 ? QStringLiteral("/std525") : QStringLiteral("/std625"))).toULongLong();
    if (linesOf(std) != lines) {
        v4l2_std_id detected = 0;
        xioctl(m_fd, VIDIOC_QUERYSTD, &detected);
        if (lines == 525) {
            std = (detected & V4L2_STD_NTSC) || !(detected & V4L2_STD_525_60) ? V4L2_STD_NTSC_M : (detected & V4L2_STD_525_60);
        } else {
            std = (detected & V4L2_STD_PAL) || !(detected & V4L2_STD_625_50) ? V4L2_STD_PAL
                : (detected & V4L2_STD_SECAM) ? V4L2_STD_SECAM : (detected & V4L2_STD_625_50);
        }
    }
    if (xioctl(m_fd, VIDIOC_S_STD, &std) < 0) {
        if (errorMessage) {
            *errorMessage = QString::fromLocal8Bit(strerror(errno));
        }
        return false;
    }
    m_reportedLines = lines;
    m_knownLines = lines;
    m_pendingLines = 0;
    refreshStatus();
    return true;
#else
    Q_UNUSED(lines);
    if (errorMessage) {
        *errorMessage = QStringLiteral("not supported on this platform");
    }
    return false;
#endif
}

QString UvcControls::fieldOrder() {
#ifdef Q_OS_LINUX
    Use use(this);
    v4l2_format format{};
    format.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    if (!m_present || !use.ok || xioctl(m_fd, VIDIOC_G_FMT, &format) < 0) {
        return QString();
    }
    switch (format.fmt.pix.field) {
    case V4L2_FIELD_NONE:
        return QStringLiteral("prog");
    case V4L2_FIELD_INTERLACED_TB:
        return QStringLiteral("tff");
    case V4L2_FIELD_INTERLACED_BT:
        return QStringLiteral("bff");
    case V4L2_FIELD_INTERLACED:
        // by the V4L2 spec: bottom field first for 525 lines, top for 625
        return format.fmt.pix.height == 480 || format.fmt.pix.height == 486 ? QStringLiteral("bff") : QStringLiteral("tff");
    default:
        return QString();
    }
#else
    return QString();
#endif
}

void UvcControls::watchStandard() {
    if (!m_present) {
        return;
    }
    const int detected = detectedLines();
    const int current = currentLines();
    // a driver that follows the source itself (gvusb2 while idle): the
    // size, rate and preview still have to follow it
    if (current != 0 && m_knownLines != 0 && current != m_knownLines) {
        m_knownLines = current;
        m_pendingLines = 0;
        m_reportedLines = current;
        emit inputStandardChanged(current);
        return;
    }
    if (current != 0) {
        m_knownLines = current;
    }
    if (detected == 0 || current == 0 || detected == current) {
        m_pendingLines = 0;
        if (detected == current) {
            m_reportedLines = 0;
        }
        return;
    }
    // the same other standard twice in a row (about 2 s): a real switch,
    // not a dropout while a tape winds or a source changes
    if (detected != m_pendingLines) {
        m_pendingLines = detected;
        return;
    }
    if (detected != m_reportedLines) {
        m_reportedLines = detected;
        emit inputStandardChanged(detected);
    }
}

namespace {
// "White Balance Temperature, Auto" -> "white_balance_temperature_auto"
QString cliName(const QString& label) {
    QString name;
    for (const QChar c : label.toLower()) {
        if (c.isLetterOrNumber()) {
            name += c;
        } else if (!name.isEmpty() && !name.endsWith(QLatin1Char('_'))) {
            name += QLatin1Char('_');
        }
    }
    while (name.endsWith(QLatin1Char('_'))) {
        name.chop(1);
    }
    return name;
}
}  // namespace

QStringList UvcControls::describeControls() {
    QStringList lines;
    if (!m_present) {
        return lines;
    }
    const auto comboLine = [](const QString& name, const QComboBox* combo) {
        QStringList items;
        for (int i = 0; i < combo->count(); ++i) {
            items << combo->itemText(i);
        }
        return QStringLiteral("%1=%2  (%3)").arg(name, combo->currentText(), items.join(QStringLiteral(" | ")));
    };
    if (m_inputCombo->count() > 0) {
        lines << comboLine(QStringLiteral("input"), m_inputCombo);
    }
    if (m_standardCombo->count() > 0) {
        lines << comboLine(QStringLiteral("standard"), m_standardCombo);
    }
#ifdef Q_OS_LINUX
    Use use(this);
    for (const Control& control : m_controls) {
        QString value;
        if (use.ok && control.type != V4L2_CTRL_TYPE_BUTTON) {
            v4l2_control c{};
            c.id = control.id;
            if (xioctl(m_fd, VIDIOC_G_CTRL, &c) == 0) {
                value = QString::number(c.value);
            }
        }
        QString range;
        for (QWidget* w : control.widgets) {
            if (auto* combo = qobject_cast<QComboBox*>(w)) {
                QStringList items;
                for (int i = 0; i < combo->count(); ++i) {
                    items << QStringLiteral("%1:%2").arg(combo->itemData(i).toInt()).arg(combo->itemText(i));
                    if (combo->itemData(i).toString() == value) {
                        value = QStringLiteral("%1 (%2)").arg(value, combo->itemText(i));
                    }
                }
                range = items.join(QStringLiteral(" | "));
            }
        }
        if (range.isEmpty()) {
            range = control.type == V4L2_CTRL_TYPE_BOOLEAN ? QStringLiteral("0 | 1")
                  : control.type == V4L2_CTRL_TYPE_BUTTON  ? QStringLiteral("button")
                  : QStringLiteral("%1..%2 step %3, default %4").arg(control.minimum).arg(control.maximum).arg(control.step).arg(control.defaultValue);
        }
        lines << QStringLiteral("%1=%2  (%3%4)").arg(cliName(control.name), value, range, control.readOnly ? QStringLiteral(", read-only") : QString());
    }
#endif
    return lines;
}

bool UvcControls::setControlByName(const QString& name, const QString& value, QString* errorMessage) {
    const auto fail = [errorMessage](const QString& text) {
        if (errorMessage) {
            *errorMessage = text;
        }
        return false;
    };
    if (!m_present) {
        return fail(QStringLiteral("no UVC device is open"));
    }
    // input / standard: through their combos, as a click there
    for (const auto& pseudo : {qMakePair(QStringLiteral("input"), m_inputCombo), qMakePair(QStringLiteral("standard"), m_standardCombo)}) {
        if (name != pseudo.first) {
            continue;
        }
        QComboBox* combo = pseudo.second;
        int index = combo->findText(value, Qt::MatchFixedString);
        if (index < 0) {
            bool numeric = false;
            const int n = value.toInt(&numeric);
            index = numeric && n >= 0 && n < combo->count() ? n : -1;
        }
        if (index < 0) {
            return fail(QStringLiteral("%1 has no entry \"%2\"").arg(name, value));
        }
        combo->setCurrentIndex(index);
        emit combo->activated(index);
        return true;
    }
#ifdef Q_OS_LINUX
    for (const Control& control : m_controls) {
        if (cliName(control.name) != name) {
            continue;
        }
        if (control.readOnly) {
            return fail(QStringLiteral("%1 is read-only").arg(name));
        }
        int number = 0;
        bool ok = false;
        number = value.toInt(&ok);
        if (!ok) {
            // a menu entry by its label
            for (QWidget* w : control.widgets) {
                if (auto* combo = qobject_cast<QComboBox*>(w)) {
                    const int index = combo->findText(value, Qt::MatchFixedString);
                    if (index >= 0) {
                        number = combo->itemData(index).toInt();
                        ok = true;
                    }
                }
            }
        }
        if (!ok && control.type != V4L2_CTRL_TYPE_BUTTON) {
            return fail(QStringLiteral("%1: \"%2\" is not a value").arg(name, value));
        }
        if (control.type != V4L2_CTRL_TYPE_BUTTON && control.type != V4L2_CTRL_TYPE_MENU
            && control.type != V4L2_CTRL_TYPE_INTEGER_MENU && (number < control.minimum || number > control.maximum)) {
            return fail(QStringLiteral("%1: %2 is outside %3..%4").arg(name).arg(number).arg(control.minimum).arg(control.maximum));
        }
        setControl(control.id, control.type == V4L2_CTRL_TYPE_BUTTON ? 1 : number, control.type != V4L2_CTRL_TYPE_BUTTON);
        return true;
    }
#endif
    return fail(QStringLiteral("no control named %1 (uvc-controls lists them)").arg(name));
}
