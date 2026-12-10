#include "UvcControls.h"
#include "UvcCapture.h"

#include <QCheckBox>
#include <QComboBox>
#include <QGridLayout>
#include <QHash>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QSettings>
#include <QSignalBlocker>
#include <QSlider>
#include <QSpinBox>
#include <QTextDocumentFragment>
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

#ifndef Q_OS_LINUX
// the panel's control types: V4L2's numbers, which the shared widget code uses
enum : int {
    V4L2_CTRL_TYPE_INTEGER = 1,
    V4L2_CTRL_TYPE_BOOLEAN = 2,
    V4L2_CTRL_TYPE_MENU = 3,
    V4L2_CTRL_TYPE_BUTTON = 4,
    V4L2_CTRL_TYPE_CTRL_CLASS = 6,
    V4L2_CTRL_TYPE_INTEGER_MENU = 9,
};
#endif

#ifdef Q_OS_MACOS
namespace {
// the GV-USB2 direct's controls (Uvc::kGvusb2Controls), by index: the ids
// clear of V4L2's and DirectShow's
constexpr quint32 kGvusb2Base = 0x2000;

QString gvusb2InputName(bool svideo) {
    return svideo ? QStringLiteral("S-Video") : QStringLiteral("Composite");
}
}  // namespace
#endif

#ifdef Q_OS_WIN
#include <windows.h>
#include <dshow.h>
#include <dvdmedia.h>

#include <string>

namespace {
// DirectShow controls: IAMVideoProcAmp's properties, by number (the saved
// values key on it, offset clear of V4L2's ids)
constexpr quint32 kProcAmpBase = 0x1000;
struct ProcAmpInfo {
    long prop;
    const char* name;
    bool boolean;
};
const ProcAmpInfo kProcAmp[] = {
    {VideoProcAmp_Brightness, "Brightness", false},
    {VideoProcAmp_Contrast, "Contrast", false},
    {VideoProcAmp_Hue, "Hue", false},
    {VideoProcAmp_Saturation, "Saturation", false},
    {VideoProcAmp_Sharpness, "Sharpness", false},
    {VideoProcAmp_Gamma, "Gamma", false},
    {VideoProcAmp_ColorEnable, "Colour Enable", true},
    {VideoProcAmp_WhiteBalance, "White Balance", false},
    {VideoProcAmp_BacklightCompensation, "Backlight Compensation", false},
    {VideoProcAmp_Gain, "Gain", false},
};
struct TvFormat {
    long bit;
    const char* name;
};
const TvFormat kTvFormats[] = {
    {AnalogVideo_NTSC_M, "NTSC-M"},   {AnalogVideo_NTSC_M_J, "NTSC-J"},  {AnalogVideo_NTSC_433, "NTSC-4.43"},
    {AnalogVideo_PAL_B, "PAL-B"},     {AnalogVideo_PAL_D, "PAL-D"},      {AnalogVideo_PAL_G, "PAL-G"},
    {AnalogVideo_PAL_H, "PAL-H"},     {AnalogVideo_PAL_I, "PAL-I"},      {AnalogVideo_PAL_M, "PAL-M"},
    {AnalogVideo_PAL_N, "PAL-N"},     {AnalogVideo_PAL_60, "PAL-60"},    {AnalogVideo_PAL_N_COMBO, "PAL-N combo"},
    {AnalogVideo_SECAM_B, "SECAM-B"}, {AnalogVideo_SECAM_D, "SECAM-D"},  {AnalogVideo_SECAM_G, "SECAM-G"},
    {AnalogVideo_SECAM_H, "SECAM-H"}, {AnalogVideo_SECAM_K, "SECAM-K"},  {AnalogVideo_SECAM_K1, "SECAM-K1"},
    {AnalogVideo_SECAM_L, "SECAM-L"}, {AnalogVideo_SECAM_L1, "SECAM-L1"},
};

// a crossbar video input's connector, as V4L2 drivers name their inputs
QString connectorName(long type) {
    switch (type) {
    case PhysConn_Video_Tuner: return QStringLiteral("Tuner");
    case PhysConn_Video_Composite: return QStringLiteral("Composite");
    case PhysConn_Video_SVideo: return QStringLiteral("S-Video");
    case PhysConn_Video_RGB: return QStringLiteral("RGB");
    case PhysConn_Video_YRYBY: return QStringLiteral("Component");
    case PhysConn_Video_SerialDigital: return QStringLiteral("SDI");
    case PhysConn_Video_ParallelDigital: return QStringLiteral("Parallel digital");
    case PhysConn_Video_SCSI: return QStringLiteral("SCSI");
    case PhysConn_Video_AUX: return QStringLiteral("AUX");
    case PhysConn_Video_1394: return QStringLiteral("1394");
    case PhysConn_Video_USB: return QStringLiteral("USB");
    case PhysConn_Video_SCART: return QStringLiteral("SCART");
    case PhysConn_Video_Black: return QStringLiteral("Black");
    default: return QStringLiteral("Input type %1").arg(type);
    }
}

// the crossbar's video decoder output, or -1
long crossbarDecoderOut(IAMCrossbar* crossbar) {
    long outputs = 0;
    long inputs = 0;
    if (!crossbar || FAILED(crossbar->get_PinCounts(&outputs, &inputs))) {
        return -1;
    }
    for (long i = 0; i < outputs; ++i) {
        long related = 0;
        long type = 0;
        if (SUCCEEDED(crossbar->get_CrossbarPinInfo(FALSE, i, &related, &type)) && type == PhysConn_Video_VideoDecoder) {
            return i;
        }
    }
    return -1;
}

// 525 / 625 for a TV format, 0 for none
int linesOfFormat(long format) {
    if (!format) {
        return 0;
    }
    return (format & (AnalogVideo_NTSC_Mask | AnalogVideo_PAL_M | AnalogVideo_PAL_60)) ? 525 : 625;
}

// the display name of the video capture device called friendlyName (the
// name ffmpeg and the UVC tab use), or empty
QString dsMonikerFor(const QString& friendlyName) {
    QString found;
    ICreateDevEnum* devEnum = nullptr;
    if (FAILED(CoCreateInstance(CLSID_SystemDeviceEnum, nullptr, CLSCTX_INPROC_SERVER, IID_ICreateDevEnum,
                                reinterpret_cast<void**>(&devEnum)))) {
        return found;
    }
    IEnumMoniker* monikers = nullptr;
    if (devEnum->CreateClassEnumerator(CLSID_VideoInputDeviceCategory, &monikers, 0) == S_OK) {
        IMoniker* moniker = nullptr;
        while (found.isEmpty() && monikers->Next(1, &moniker, nullptr) == S_OK) {
            IPropertyBag* bag = nullptr;
            if (SUCCEEDED(moniker->BindToStorage(nullptr, nullptr, IID_IPropertyBag, reinterpret_cast<void**>(&bag)))) {
                VARIANT name;
                VariantInit(&name);
                if (SUCCEEDED(bag->Read(L"FriendlyName", &name, nullptr)) && name.vt == VT_BSTR
                    && QString::fromWCharArray(name.bstrVal) == friendlyName) {
                    IBindCtx* context = nullptr;
                    LPOLESTR display = nullptr;
                    if (SUCCEEDED(CreateBindCtx(0, &context)) && SUCCEEDED(moniker->GetDisplayName(context, nullptr, &display)) && display) {
                        found = QString::fromWCharArray(display);
                        CoTaskMemFree(display);
                    }
                    if (context) {
                        context->Release();
                    }
                }
                VariantClear(&name);
                bag->Release();
            }
            moniker->Release();
        }
        monikers->Release();
    }
    devEnum->Release();
    return found;
}

IBaseFilter* dsBind(const QString& display) {
    IBindCtx* context = nullptr;
    IMoniker* moniker = nullptr;
    IBaseFilter* filter = nullptr;
    ULONG eaten = 0;
    if (FAILED(CreateBindCtx(0, &context))) {
        return nullptr;
    }
    const std::wstring name = display.toStdWString();
    if (SUCCEEDED(MkParseDisplayName(context, name.c_str(), &eaten, &moniker)) && moniker) {
        moniker->BindToObject(context, nullptr, IID_IBaseFilter, reinterpret_cast<void**>(&filter));
        moniker->Release();
    }
    context->Release();
    return filter;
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
#ifdef Q_OS_WIN
    HRESULT com = E_FAIL;
    // the bound filter and its control interfaces, let go of
    static void release(UvcControls* c) {
        if (c->m_dsProcAmp) {
            static_cast<IAMVideoProcAmp*>(c->m_dsProcAmp)->Release();
        }
        if (c->m_dsDecoder) {
            static_cast<IAMAnalogVideoDecoder*>(c->m_dsDecoder)->Release();
        }
        if (c->m_dsCrossbar) {
            static_cast<IAMCrossbar*>(c->m_dsCrossbar)->Release();
        }
        if (c->m_dsFilter) {
            static_cast<IBaseFilter*>(c->m_dsFilter)->Release();
        }
        c->m_dsProcAmp = c->m_dsDecoder = c->m_dsCrossbar = c->m_dsFilter = nullptr;
    }
#endif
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
#elif defined(Q_OS_WIN)
        // DirectShow: the device's filter, bound for this operation. Binding
        // only creates the filter (no capture starts): the GV-USB2 filter
        // never opens the stick for its controls or status
        com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        if (c->m_dsFilter) {
            ok = true;
            return;
        }
        if (c->m_device.isEmpty()) {
            return;
        }
        if (c->m_moniker.isEmpty()) {
            c->m_moniker = dsMonikerFor(c->m_device);
        }
        IBaseFilter* filter = c->m_moniker.isEmpty() ? nullptr : dsBind(c->m_moniker);
        if (!filter) {   // the list changed: find it by name again
            c->m_moniker = dsMonikerFor(c->m_device);
            filter = c->m_moniker.isEmpty() ? nullptr : dsBind(c->m_moniker);
        }
        if (!filter) {
            return;
        }
        filter->QueryInterface(IID_IAMVideoProcAmp, &c->m_dsProcAmp);
        filter->QueryInterface(IID_IAMAnalogVideoDecoder, &c->m_dsDecoder);
        // inputs: a crossbar on the device's filter itself (the GV-USB2
        // driver: Composite / S-Video, one device as on Linux)
        filter->QueryInterface(IID_IAMCrossbar, &c->m_dsCrossbar);
        c->m_dsFilter = filter;
        ok = opened = true;
#elif defined(Q_OS_MACOS)
        // the GV-USB2 direct: nothing to open (files); AVFoundation devices
        // show no controls
        ok = Uvc::isGvusb2Direct(c->m_device);
#endif
    }
    ~Use() {
#ifdef Q_OS_LINUX
        if (opened && c->m_fd >= 0) {
            ::close(c->m_fd);
            c->m_fd = -1;
        }
#elif defined(Q_OS_WIN)
        if (opened) {
            release(c);
        }
        if (SUCCEEDED(com)) {
            CoUninitialize();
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
#elif defined(Q_OS_WIN)
    connect(m_inputCombo, qOverload<int>(&QComboBox::activated), this, [this](int index) {
        if (!m_present || m_updating) {
            return;
        }
        Use use(this);
        if (!use.ok) {
            deviceGone();
            return;
        }
        auto* crossbar = static_cast<IAMCrossbar*>(m_dsCrossbar);
        const int input = m_inputCombo->itemData(index).toInt();
        const HRESULT hr = crossbar && m_dsCrossbarOut >= 0 ? crossbar->Route(m_dsCrossbarOut, input) : E_NOINTERFACE;
        if (FAILED(hr)) {
            emit message(QStringLiteral("UVC input %1: error 0x%2").arg(m_inputCombo->itemText(index)).arg(quint32(hr), 8, 16, QLatin1Char('0')));
        } else {
            QSettings().setValue(settingsGroup() + QStringLiteral("/input"), input);
            emit message(QStringLiteral("UVC input: %1").arg(m_inputCombo->itemText(index)));
        }
        refreshStatus();
    });
    connect(m_standardCombo, qOverload<int>(&QComboBox::activated), this, [this](int index) {
        if (!m_present || m_updating) {
            return;
        }
        Use use(this);
        auto* decoder = static_cast<IAMAnalogVideoDecoder*>(m_dsDecoder);
        if (!use.ok || !decoder) {
            return;
        }
        const long format = long(m_standardCombo->itemData(index).toLongLong());
        const HRESULT hr = decoder->put_TVFormat(format);
        if (FAILED(hr)) {
            const QString why = hr == VFW_E_NOT_STOPPED ? QStringLiteral("stop the preview or recording first (the picture size changes)")
                                                        : QStringLiteral("error 0x%1").arg(quint32(hr), 8, 16, QLatin1Char('0'));
            emit message(QStringLiteral("UVC standard %1: %2").arg(m_standardCombo->itemText(index), why));
        } else {
            emit message(QStringLiteral("UVC standard: %1").arg(m_standardCombo->itemText(index)));
            QSettings().setValue(settingsGroup() + (linesOfFormat(format) == 525 ? QStringLiteral("/std525") : QStringLiteral("/std625")),
                                 qlonglong(format));
        }
        refreshStatus();
    });
#elif defined(Q_OS_MACOS)
    // the GV-USB2 direct: its input in the shared controls file, which a
    // running capture follows within 250 ms
    connect(m_inputCombo, qOverload<int>(&QComboBox::activated), this, [this](int index) {
        if (!m_present || m_updating || !Uvc::isGvusb2Direct(m_device)) {
            return;
        }
        Uvc::Gvusb2Controls controls = Uvc::gvusb2LoadControls();
        controls.svideo = m_inputCombo->itemData(index).toInt() == 1;
        QString error;
        if (!Uvc::gvusb2SaveControls(controls, &error)) {
            emit message(QStringLiteral("UVC input %1: %2").arg(m_inputCombo->itemText(index), error));
        } else {
            emit message(QStringLiteral("UVC input: %1").arg(m_inputCombo->itemText(index)));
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
#elif defined(Q_OS_WIN)
    Use::release(this);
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
#elif defined(Q_OS_WIN)
    m_moniker.clear();
    if (!device.isEmpty()) {
        Use use(this);
        if (!use.ok) {
            emit message(QStringLiteral("UVC controls: %1 is not available").arg(device));
        } else {
            m_card = device;   // the DirectShow name keys the saved values
            m_present = true;
        }
    }
#elif defined(Q_OS_MACOS)
    // the GV-USB2 direct: its settings are the shared file's, there whether
    // or not the stick is plugged in (a capture applies them)
    m_gvusb2Lines = 0;
    if (Uvc::isGvusb2Direct(device)) {
        m_card = QStringLiteral("GV-USB2");
        m_present = true;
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
#elif defined(Q_OS_WIN)
    Use use(this);
    if (!use.ok) {
        return;
    }
    m_card = m_device;
    m_present = true;
    emit message(QStringLiteral("UVC %1: device back").arg(m_card));
    rebuild();
    applySaved();
#elif defined(Q_OS_MACOS)
    if (Uvc::isGvusb2Direct(m_device)) {
        m_present = true;
        rebuild();
    }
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
#if defined(Q_OS_LINUX) || defined(Q_OS_WIN) || defined(Q_OS_MACOS)
    Use use(this);   // one open for the whole rebuild
    open = open && use.ok;
#endif
    if (!open) {
        m_present = false;
#if defined(Q_OS_MACOS)
        m_status->setText(m_device.isEmpty() ? QStringLiteral("Choose a video device to see its controls.")
                                             : QStringLiteral("AVFoundation gives no controls for this device "
                                                              "(the GV-USB2 has them: input, picture and signal)."));
#elif defined(Q_OS_LINUX) || defined(Q_OS_WIN)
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
#elif defined(Q_OS_WIN)
    // inputs: the video inputs the device's crossbar routes to its decoder
    {
        QSignalBlocker block(m_inputCombo);
        auto* crossbar = static_cast<IAMCrossbar*>(m_dsCrossbar);
        m_dsCrossbarOut = crossbarDecoderOut(crossbar);
        long outputs = 0;
        long inputs = 0;
        if (m_dsCrossbarOut >= 0 && SUCCEEDED(crossbar->get_PinCounts(&outputs, &inputs))) {
            QHash<long, int> seen;
            for (long i = 0; i < inputs; ++i) {
                long related = 0;
                long type = 0;
                if (FAILED(crossbar->get_CrossbarPinInfo(TRUE, i, &related, &type)) || type >= PhysConn_Audio_Tuner
                    || crossbar->CanRoute(m_dsCrossbarOut, i) != S_OK) {
                    continue;
                }
                const int count = ++seen[type];
                m_inputCombo->addItem(count > 1 ? QStringLiteral("%1 %2").arg(connectorName(type)).arg(count) : connectorName(type), int(i));
            }
            long current = -1;
            if (SUCCEEDED(crossbar->get_IsRoutedTo(m_dsCrossbarOut, &current))) {
                m_inputCombo->setCurrentIndex(qMax(0, m_inputCombo->findData(int(current))));
            }
        }
        m_inputCombo->setEnabled(m_inputCombo->count() > 1);
    }
    // standards (analog devices only)
    {
        QSignalBlocker block(m_standardCombo);
        long formats = 0;
        auto* decoder = static_cast<IAMAnalogVideoDecoder*>(m_dsDecoder);
        if (decoder && SUCCEEDED(decoder->get_AvailableTVFormats(&formats))) {
            for (const TvFormat& format : kTvFormats) {
                if (formats & format.bit) {
                    m_standardCombo->addItem(QString::fromLatin1(format.name), qlonglong(format.bit));
                }
            }
        }
        m_standardCombo->setEnabled(m_standardCombo->count() > 0);
        if (m_standardCombo->count() == 0) {
            m_standardCombo->addItem(QStringLiteral("(digital)"));
        }
    }
    // controls: every IAMVideoProcAmp property the device gives a range for
    if (auto* procamp = static_cast<IAMVideoProcAmp*>(m_dsProcAmp)) {
        for (const ProcAmpInfo& info : kProcAmp) {
            long minimum = 0, maximum = 0, step = 0, defaultValue = 0, caps = 0;
            if (procamp->GetRange(info.prop, &minimum, &maximum, &step, &defaultValue, &caps) != S_OK) {
                continue;
            }
            Control control;
            control.id = kProcAmpBase + quint32(info.prop);
            control.type = info.boolean ? V4L2_CTRL_TYPE_BOOLEAN : V4L2_CTRL_TYPE_INTEGER;
            control.name = QString::fromLatin1(info.name);
            control.minimum = int(minimum);
            control.maximum = int(maximum);
            control.step = qMax(1, int(step));
            control.defaultValue = int(defaultValue);
            control.readOnly = !(caps & VideoProcAmp_Flags_Manual);
            addControl(control, {});
        }
    }
    m_resetButton->setEnabled(!m_controls.isEmpty());
#elif defined(Q_OS_MACOS)
    // the GV-USB2 direct: its two inputs; the standard is the capture's
    // (the UVC size and rate, or on Auto the source's): shown, not chosen
    {
        QSignalBlocker block(m_inputCombo);
        m_inputCombo->addItem(gvusb2InputName(false), 0);
        m_inputCombo->addItem(gvusb2InputName(true), 1);
        m_inputCombo->setEnabled(true);
    }
    {
        QSignalBlocker block(m_standardCombo);
        m_standardCombo->addItem(QStringLiteral("NTSC"), 525);
        m_standardCombo->addItem(QStringLiteral("PAL"), 625);
        m_standardCombo->setCurrentIndex(-1);   // not known before a capture
        m_standardCombo->setEnabled(false);
        m_standardCombo->setToolTip(QStringLiteral("The GV-USB2 captures in the standard of the UVC size and rate;\n"
                                                   "with both on Auto, in the source's (and it follows a change)."));
    }
    for (int i = 0; i < Uvc::kGvusb2ControlCount; ++i) {
        const Uvc::Gvusb2Control& info = Uvc::kGvusb2Controls[i];
        Control control;
        control.id = kGvusb2Base + quint32(i);
        control.type = V4L2_CTRL_TYPE_INTEGER;
        control.name = QString::fromLatin1(info.label);
        control.minimum = 0;
        control.maximum = info.maximum;
        control.defaultValue = info.defaultValue;
        addControl(control, {});
    }
    m_resetButton->setEnabled(true);
#endif
    m_updating = false;
    refreshValues();
    refreshStatus();
}

void UvcControls::addControl(Control control, const QList<QPair<int, QString>>& menu) {
    const int row = m_grid->rowCount();
#if defined(Q_OS_LINUX) || defined(Q_OS_WIN) || defined(Q_OS_MACOS)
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
#elif defined(Q_OS_WIN)
    if (!m_present) {
        return;
    }
    Use use(this);
    if (!use.ok) {
        deviceGone();
        return;
    }
    auto* procamp = static_cast<IAMVideoProcAmp*>(m_dsProcAmp);
    const HRESULT hr = procamp ? procamp->Set(long(id - kProcAmpBase), value, VideoProcAmp_Flags_Manual) : E_NOINTERFACE;
    if (FAILED(hr)) {
        for (const Control& control : m_controls) {
            if (control.id == id) {
                emit message(QStringLiteral("UVC %1 = %2: error 0x%3").arg(control.name).arg(value).arg(quint32(hr), 8, 16, QLatin1Char('0')));
            }
        }
    } else if (remember) {
        QSettings().setValue(QStringLiteral("%1/%2").arg(settingsGroup()).arg(id), value);
    }
    refreshValues();
#elif defined(Q_OS_MACOS)
    // the GV-USB2 direct: into the shared file (kept there: no QSettings)
    Q_UNUSED(remember)
    const int index = int(id - kGvusb2Base);
    if (!m_present || index < 0 || index >= Uvc::kGvusb2ControlCount) {
        return;
    }
    Uvc::Gvusb2Controls controls = Uvc::gvusb2LoadControls();
    controls.values[index] = value;
    QString error;
    if (!Uvc::gvusb2SaveControls(controls, &error)) {
        emit message(QStringLiteral("UVC %1 = %2: %3").arg(QString::fromLatin1(Uvc::kGvusb2Controls[index].label)).arg(value).arg(error));
    }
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
#elif defined(Q_OS_WIN)
    if (!m_present) {
        return;
    }
    Use use(this);
    if (!use.ok) {
        deviceGone();
        return;
    }
    auto* procamp = static_cast<IAMVideoProcAmp*>(m_dsProcAmp);
    m_updating = true;
    for (const Control& control : m_controls) {
        long value = 0;
        long flags = 0;
        const bool read = procamp && procamp->Get(long(control.id - kProcAmpBase), &value, &flags) == S_OK;
        // a property on automatic: its manual value is not in use
        const bool automatic = read && (flags & VideoProcAmp_Flags_Auto);
        if (control.label) {
            control.label->setEnabled(!automatic);
        }
        for (QWidget* w : control.widgets) {
            w->setEnabled(!control.readOnly && !automatic && read);
            if (!read) {
                continue;
            }
            if (auto* slider = qobject_cast<QSlider*>(w)) {
                if (!slider->isSliderDown()) {
                    slider->setValue(int(value));
                }
            } else if (auto* spin = qobject_cast<QSpinBox*>(w)) {
                if (!spin->hasFocus()) {
                    spin->setValue(int(value));
                }
            } else if (auto* check = qobject_cast<QCheckBox*>(w)) {
                check->setChecked(value != 0);
            }
        }
    }
    m_updating = false;
#elif defined(Q_OS_MACOS)
    if (!m_present || !Uvc::isGvusb2Direct(m_device)) {
        return;
    }
    // the shared file, which another program can change too
    const Uvc::Gvusb2Controls controls = Uvc::gvusb2LoadControls();
    m_updating = true;
    for (const Control& control : m_controls) {
        const int index = int(control.id - kGvusb2Base);
        if (index < 0 || index >= Uvc::kGvusb2ControlCount) {
            continue;
        }
        for (QWidget* w : control.widgets) {
            w->setEnabled(true);
            if (auto* slider = qobject_cast<QSlider*>(w)) {
                if (!slider->isSliderDown()) {
                    slider->setValue(controls.values[index]);
                }
            } else if (auto* spin = qobject_cast<QSpinBox*>(w)) {
                if (!spin->hasFocus()) {
                    spin->setValue(controls.values[index]);
                }
            }
        }
    }
    if (m_inputCombo->currentData().toInt() != int(controls.svideo)) {
        QSignalBlocker block(m_inputCombo);
        m_inputCombo->setCurrentIndex(qMax(0, m_inputCombo->findData(int(controls.svideo))));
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
#elif defined(Q_OS_WIN)
    if (!m_present) {
        return;
    }
    Use use(this);
    if (!use.ok) {
        deviceGone();
        return;
    }
    // the input, which another application can change too
    auto* crossbar = static_cast<IAMCrossbar*>(m_dsCrossbar);
    long routed = -1;
    if (crossbar && m_dsCrossbarOut >= 0 && SUCCEEDED(crossbar->get_IsRoutedTo(m_dsCrossbarOut, &routed))
        && m_inputCombo->currentData().toInt() != int(routed)) {
        QSignalBlocker block(m_inputCombo);
        m_inputCombo->setCurrentIndex(qMax(0, m_inputCombo->findData(int(routed))));
    }
    auto* decoder = static_cast<IAMAnalogVideoDecoder*>(m_dsDecoder);
    if (!decoder) {
        m_status->setText(QStringLiteral("Signal: not reported by this device"));
        return;
    }
    long locked = 0;
    const HRESULT hr = decoder->get_HorizontalLocked(&locked);
    QString signal;
    if (FAILED(hr)) {
        // the GV-USB2 driver reports the signal from the capture, not by
        // opening the stick: known while a preview or recording runs
        signal = QStringLiteral("<span style='color:#a0a0a0'>&#9679; Signal shown while the device captures</span> "
                                "(preview or recording)");
    } else if (locked) {
        signal = QStringLiteral("<span style='color:#40b040'>&#9679; Signal locked</span>");
    } else {
        signal = QStringLiteral("<span style='color:#e05050'>&#9679; No signal / not locked</span> - check the cable, "
                                "the input and that the source is playing");
    }
    long format = 0;
    if (SUCCEEDED(decoder->get_TVFormat(&format))) {
        QSignalBlocker block(m_standardCombo);
        const int match = m_standardCombo->findData(qlonglong(format));
        if (match >= 0) {
            m_standardCombo->setCurrentIndex(match);
            signal += QStringLiteral(" &middot; %1").arg(m_standardCombo->itemText(match).toHtmlEscaped());
        }
    }
    m_status->setText(signal);
#elif defined(Q_OS_MACOS)
    if (!m_present || !Uvc::isGvusb2Direct(m_device)) {
        return;
    }
    // the signal is known while a capture runs: gvusb2-capture writes it
    // every 250 ms (also one started by the script, or another program)
    const Uvc::Gvusb2Status status = Uvc::gvusb2LoadStatus();
    const int lines = currentLines();
    QString signal;
    if (!status.fresh || !status.streaming) {
        signal = QStringLiteral("<span style='color:#a0a0a0'>&#9679; Signal shown while the GV-USB2 captures</span> "
                                "(preview or recording); the controls apply to it at once, and are kept for the next capture");
    } else {
        const QString input = gvusb2InputName(status.svideo);
        if (!status.present) {
            signal = QStringLiteral("<span style='color:#e05050'>&#9679; No signal</span> on %1 - check the cable, the input and "
                                    "that the source is playing").arg(input);
        } else if (!status.locked) {
            signal = QStringLiteral("<span style='color:#e0a030'>&#9679; Signal, not locked</span> on %1").arg(input);
        } else {
            signal = QStringLiteral("<span style='color:#40b040'>&#9679; Signal locked</span> on %1").arg(input);
        }
        signal += QStringLiteral(" &middot; capturing %1").arg(status.pal ? QStringLiteral("PAL") : QStringLiteral("NTSC"));
        if (status.locked && status.is50hz != status.pal) {
            signal += QStringLiteral(" (the source is %1)").arg(status.is50hz ? QStringLiteral("PAL") : QStringLiteral("NTSC"));
        }
        if (status.missing > 0) {
            signal += QStringLiteral(" &middot; %1 frames missing").arg(status.missing);
        }
    }
    m_status->setText(signal);
    {
        QSignalBlocker block(m_standardCombo);
        m_standardCombo->setCurrentIndex(lines != 0 ? m_standardCombo->findData(lines) : -1);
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
#elif defined(Q_OS_WIN)
    Use use(this);
    auto* procamp = static_cast<IAMVideoProcAmp*>(m_dsProcAmp);
    if (!m_present || !use.ok || !procamp) {
        return;
    }
    QSettings settings;
    settings.beginGroup(settingsGroup());
    bool changed = false;
    const QVariant input = settings.value(QStringLiteral("input"));
    auto* crossbar = static_cast<IAMCrossbar*>(m_dsCrossbar);
    if (input.isValid() && crossbar && m_dsCrossbarOut >= 0 && m_inputCombo->findData(input.toInt()) >= 0) {
        long current = -1;
        if (SUCCEEDED(crossbar->get_IsRoutedTo(m_dsCrossbarOut, &current)) && current != input.toInt()
            && SUCCEEDED(crossbar->Route(m_dsCrossbarOut, input.toInt()))) {
            changed = true;
        }
    }
    for (const Control& control : m_controls) {
        const QVariant value = settings.value(QString::number(control.id));
        if (!value.isValid() || control.readOnly) {
            continue;
        }
        long current = 0;
        long flags = 0;
        const long prop = long(control.id - kProcAmpBase);
        if (procamp->Get(prop, &current, &flags) == S_OK && current != value.toInt()
            && SUCCEEDED(procamp->Set(prop, value.toInt(), VideoProcAmp_Flags_Manual))) {
            changed = true;
        }
    }
    settings.endGroup();
    if (changed) {
        emit message(QStringLiteral("UVC %1: saved device settings applied").arg(m_card.isEmpty() ? m_device : m_card));
        refreshValues();
        refreshStatus();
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
#elif defined(Q_OS_WIN)
    Use use(this);
    auto* procamp = static_cast<IAMVideoProcAmp*>(m_dsProcAmp);
    if (!m_present || !use.ok || !procamp) {
        return;
    }
    QSettings settings;
    for (const Control& control : m_controls) {
        if (control.readOnly) {
            continue;
        }
        procamp->Set(long(control.id - kProcAmpBase), control.defaultValue, VideoProcAmp_Flags_Manual);
        settings.remove(QStringLiteral("%1/%2").arg(settingsGroup()).arg(control.id));
    }
    emit message(QStringLiteral("UVC %1: controls set to defaults").arg(m_card.isEmpty() ? m_device : m_card));
    refreshValues();
#elif defined(Q_OS_MACOS)
    if (!m_present || !Uvc::isGvusb2Direct(m_device)) {
        return;
    }
    // the picture controls; the input stays
    Uvc::Gvusb2Controls controls;
    controls.svideo = Uvc::gvusb2LoadControls().svideo;
    QString error;
    if (!Uvc::gvusb2SaveControls(controls, &error)) {
        emit message(QStringLiteral("UVC %1: controls not set to defaults: %2").arg(m_card, error));
    } else {
        emit message(QStringLiteral("UVC %1: controls set to defaults").arg(m_card));
    }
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
#elif defined(Q_OS_WIN)
    // S_OK only while the decoder is locked to a source (the GV-USB2 driver
    // knows it while it captures, and for 3 s after)
    Use use(this);
    auto* decoder = static_cast<IAMAnalogVideoDecoder*>(m_dsDecoder);
    long lines = 0;
    if (!m_present || !use.ok || !decoder || decoder->get_NumberOfLines(&lines) != S_OK) {
        return 0;
    }
    return lines == 525 || lines == 625 ? int(lines) : 0;
#elif defined(Q_OS_MACOS)
    // the GV-USB2 direct: the source's field rate while a capture is locked
    // to it (and in its last word, when a change of the source ended it)
    if (!m_present || !Uvc::isGvusb2Direct(m_device)) {
        return 0;
    }
    const Uvc::Gvusb2Status status = Uvc::gvusb2LoadStatus();
    return status.fresh && status.locked ? (status.is50hz ? 625 : 525) : 0;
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
#elif defined(Q_OS_WIN)
    Use use(this);
    auto* decoder = static_cast<IAMAnalogVideoDecoder*>(m_dsDecoder);
    long format = 0;
    if (!m_present || !use.ok || !decoder || FAILED(decoder->get_TVFormat(&format))) {
        return 0;
    }
    return linesOfFormat(format);
#elif defined(Q_OS_MACOS)
    // the GV-USB2 direct: what a running capture captures; else the last
    // one's (or what was switched to for the next)
    if (!m_present || !Uvc::isGvusb2Direct(m_device)) {
        return 0;
    }
    const Uvc::Gvusb2Status status = Uvc::gvusb2LoadStatus();
    if ((status.fresh && status.streaming) || (status.read && m_gvusb2Lines == 0)) {
        m_gvusb2Lines = status.pal ? 625 : 525;
    }
    return m_gvusb2Lines;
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
#elif defined(Q_OS_WIN)
    Use use(this);
    auto* decoder = static_cast<IAMAnalogVideoDecoder*>(m_dsDecoder);
    if (!m_present || !use.ok || !decoder) {
        if (errorMessage) {
            *errorMessage = QStringLiteral("the device is not available");
        }
        return false;
    }
    // the standard chosen for this family before, else NTSC-M / PAL, when
    // the device offers it
    long available = 0;
    decoder->get_AvailableTVFormats(&available);
    long format = long(QSettings().value(settingsGroup() + (lines == 525 ? QStringLiteral("/std525") : QStringLiteral("/std625"))).toLongLong());
    if (linesOfFormat(format) != lines || !(available & format)) {
        format = 0;
        for (const TvFormat& candidate : kTvFormats) {
            if ((available & candidate.bit) && linesOfFormat(candidate.bit) == lines) {
                format = candidate.bit;
                break;
            }
        }
    }
    if (!format) {
        if (errorMessage) {
            *errorMessage = QStringLiteral("the device has no %1-line standard").arg(lines);
        }
        return false;
    }
    const HRESULT hr = decoder->put_TVFormat(format);
    if (FAILED(hr)) {
        if (errorMessage) {
            *errorMessage = hr == VFW_E_NOT_STOPPED ? QStringLiteral("the device is capturing in the other standard")
                                                    : QStringLiteral("error 0x%1").arg(quint32(hr), 8, 16, QLatin1Char('0'));
        }
        return false;
    }
    m_reportedLines = lines;
    m_knownLines = lines;
    m_pendingLines = 0;
    refreshStatus();
    return true;
#elif defined(Q_OS_MACOS)
    // the GV-USB2 direct: gvusb2-capture takes the standard when it starts
    // (the size and rate the window then sets): nothing to switch here
    if (!m_present || !Uvc::isGvusb2Direct(m_device)) {
        if (errorMessage) {
            *errorMessage = QStringLiteral("not supported for this device on macOS");
        }
        return false;
    }
    m_gvusb2Lines = lines;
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
#elif defined(Q_OS_WIN)
    // the capture pin's interlace flags (VIDEOINFOHEADER2) for a picture of
    // the current standard's height; a device that gives none: unknown
    const int lines = currentLines();
    Use use(this);
    auto* filter = static_cast<IBaseFilter*>(m_dsFilter);
    if (!m_present || !use.ok || !filter || lines == 0) {
        return QString();
    }
    QString order;
    IEnumPins* pins = nullptr;
    if (FAILED(filter->EnumPins(&pins))) {
        return order;
    }
    IPin* pin = nullptr;
    while (order.isEmpty() && pins->Next(1, &pin, nullptr) == S_OK) {
        PIN_DIRECTION direction = PINDIR_INPUT;
        IEnumMediaTypes* types = nullptr;
        if (SUCCEEDED(pin->QueryDirection(&direction)) && direction == PINDIR_OUTPUT && SUCCEEDED(pin->EnumMediaTypes(&types))) {
            AM_MEDIA_TYPE* type = nullptr;
            while (order.isEmpty() && types->Next(1, &type, nullptr) == S_OK) {
                if (type->formattype == FORMAT_VideoInfo2 && type->pbFormat && type->cbFormat >= sizeof(VIDEOINFOHEADER2)) {
                    const auto* vih = reinterpret_cast<const VIDEOINFOHEADER2*>(type->pbFormat);
                    const long height = vih->bmiHeader.biHeight < 0 ? -vih->bmiHeader.biHeight : vih->bmiHeader.biHeight;
                    const bool matches = lines == 525 ? (height == 480 || height == 486) : height == 576;
                    if (matches) {
                        order = !(vih->dwInterlaceFlags & AMINTERLACE_IsInterlaced) ? QStringLiteral("prog")
                              : (vih->dwInterlaceFlags & AMINTERLACE_Field1First)   ? QStringLiteral("tff")
                                                                                     : QStringLiteral("bff");
                    }
                }
                if (type->pbFormat) {
                    CoTaskMemFree(type->pbFormat);
                }
                if (type->pUnk) {
                    type->pUnk->Release();
                }
                CoTaskMemFree(type);
            }
            types->Release();
        }
        pin->Release();
    }
    pins->Release();
    return order;
#elif defined(Q_OS_MACOS)
    // the GV-USB2 direct: two woven fields, top first (both standards)
    return m_present && Uvc::isGvusb2Direct(m_device) ? QStringLiteral("tff") : QString();
#else
    return QString();
#endif
}

void UvcControls::watchStandard() {
    if (!m_present) {
        return;
    }
    Use use(this);   // one open (bind) for both questions
    const int detected = detectedLines();
    const int current = currentLines();
    // a driver that follows the source itself (gvusb2 while idle): the
    // size, rate and preview still have to follow it. Not the GV-USB2
    // direct: it captures in what Vrecord asked for (a change there is
    // Vrecord's own), so only the source tells it to follow
    if (!Uvc::isGvusb2Direct(m_device) && current != 0 && m_knownLines != 0 && current != m_knownLines) {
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
#ifdef Q_OS_MACOS
    // the shared files now, not the last poll's
    refreshValues();
    refreshStatus();
#endif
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
#elif defined(Q_OS_WIN)
    Use use(this);
    auto* procamp = static_cast<IAMVideoProcAmp*>(m_dsProcAmp);
    for (const Control& control : m_controls) {
        QString value;
        long current = 0;
        long flags = 0;
        if (use.ok && procamp && procamp->Get(long(control.id - kProcAmpBase), &current, &flags) == S_OK) {
            value = QString::number(current);
            if (flags & VideoProcAmp_Flags_Auto) {
                value += QStringLiteral(" (auto)");
            }
        }
        const QString range = control.type == V4L2_CTRL_TYPE_BOOLEAN
            ? QStringLiteral("0 | 1")
            : QStringLiteral("%1..%2 step %3, default %4").arg(control.minimum).arg(control.maximum).arg(control.step).arg(control.defaultValue);
        lines << QStringLiteral("%1=%2  (%3%4)").arg(cliName(control.name), value, range, control.readOnly ? QStringLiteral(", read-only") : QString());
    }
#elif defined(Q_OS_MACOS)
    const Uvc::Gvusb2Controls controls = Uvc::gvusb2LoadControls();
    for (const Control& control : m_controls) {
        const int index = int(control.id - kGvusb2Base);
        if (index < 0 || index >= Uvc::kGvusb2ControlCount) {
            continue;
        }
        lines << QStringLiteral("%1=%2  (%3..%4 step 1, default %5)")
                     .arg(cliName(control.name))
                     .arg(controls.values[index])
                     .arg(control.minimum)
                     .arg(control.maximum)
                     .arg(control.defaultValue);
    }
#endif
#if defined(Q_OS_WIN) || defined(Q_OS_MACOS)
    // the status line, as plain text
    lines << QStringLiteral("signal: %1").arg(QTextDocumentFragment::fromHtml(m_status->text()).toPlainText().remove(QChar(0x25CF)).replace(QChar(0xB7), QLatin1Char('-')).trimmed());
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
        if (name == QStringLiteral("standard") && Uvc::isGvusb2Direct(m_device)) {
            return fail(QStringLiteral("the GV-USB2 captures in the standard of the UVC size and rate (UVC_SIZE_CHOICE / UVC_FPS_CHOICE; "
                                       "Auto: the source's)"));
        }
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
#if defined(Q_OS_LINUX) || defined(Q_OS_WIN) || defined(Q_OS_MACOS)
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
