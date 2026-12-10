#pragma once

// OBS-style device controls for the UVC tab: every control the capture
// device exposes (V4L2 on Linux: brightness, contrast, saturation, hue,
// sharpness, white balance, exposure ...; DirectShow on Windows: the
// IAMVideoProcAmp properties), its inputs, its video standard and the live
// signal status (Windows: IAMAnalogVideoDecoder, for analog devices such as
// the GV-USB2; macOS: the GV-USB2 direct, through the files it shares with
// gvusb2-capture - UvcCapture.h). Changes apply at once, also while a
// preview or recording streams from the device (another process may own
// the stream: a V4L2 device takes control changes from any open handle;
// the GV-USB2 DirectShow driver and gvusb2-capture hand them to the
// capturing process).
//
// Values the user sets are remembered per device (by its card name) and
// applied again when the device is chosen - as OBS keeps them per source.
//
// The device is opened only for each read or write and closed again, so the
// panel never keeps the driver busy: the driver can be unloaded or the device
// unplugged at any time. The panel then shows it disconnected, watches for it
// and rebuilds (with the saved values) once it is back.

#include <QGroupBox>
#include <QList>
#include <QString>

class QComboBox;
class QGridLayout;
class QHideEvent;
class QShowEvent;
class QLabel;
class QPushButton;
class QTimer;
class QWidget;

class UvcControls : public QGroupBox {
    Q_OBJECT
public:
    explicit UvcControls(QWidget* parent = nullptr);
    ~UvcControls() override;

    // the device the UVC tab has chosen (a /dev/videoN path on Linux; empty:
    // none). Rebuilds the controls; the same device again only refreshes.
    void setDevice(const QString& device);

    // analog capture (the input has video standards): the incoming signal's
    // line count from VIDIOC_QUERYSTD (525 / 625; 0: no lock or unknown)
    // and the switch to it: VIDIOC_S_STD, which the driver refuses while
    // the device streams (stop the preview first)
    int detectedLines();
    int currentLines();
    bool switchStandard(int lines, QString* errorMessage);
    // the field order the driver delivers (VIDIOC_G_FMT): "tff", "bff",
    // "prog", or empty when it does not say
    QString fieldOrder();
    // command-line parity (VrecordQt6 --cli uvc-controls): every control as
    // "name=value  (range / choices)", plus the input and standard; set one by
    // that name (a menu entry by its label or number, a button with any value)
    QStringList describeControls();
    bool setControlByName(const QString& name, const QString& value, QString* errorMessage);
    void resetToDefaults() { resetDefaults(); }
    // announce a standard switch again (after a recording held it back)
    void rearmStandardWatch() { m_pendingLines = 0; m_reportedLines = 0; m_knownLines = 0; }

signals:
    void message(const QString& text);   // for the activity log
    // the input changed to a signal of the other standard (stable for two
    // polls), or the driver switched itself to follow it - watched whether
    // or not the panel is shown
    void inputStandardChanged(int lines);

protected:
    void showEvent(QShowEvent* event) override;
    void hideEvent(QHideEvent* event) override;

private:
    struct Control {
        quint32 id = 0;
        int type = 0;
        QString name;
        int minimum = 0;
        int maximum = 0;
        int step = 1;
        int defaultValue = 0;
        bool readOnly = false;
        QList<QWidget*> widgets;   // the editors (slider + spin box, combo, check box ...)
        QLabel* label = nullptr;
    };

    void closeDevice();
    void rebuild();
    void clearBody();
    void addControl(Control control, const QList<QPair<int, QString>>& menu);
    void setControl(quint32 id, int value, bool remember);
    void refreshValues();
    void refreshStatus();
    void applySaved();
    void resetDefaults();
    void deviceGone();
    void tryReconnect();
    struct Use;   // opens the device for one operation (see UvcControls.cpp)
    QString settingsGroup() const;

    QString m_device;
    QString m_card;          // VIDIOC_QUERYCAP card name: keys the saved values
    int m_fd = -1;           // open only during an operation
#ifdef Q_OS_WIN
    QString m_moniker;             // the DirectShow device's moniker (found by name)
    void* m_dsFilter = nullptr;    // IBaseFilter*, bound only during an operation
    void* m_dsProcAmp = nullptr;   // IAMVideoProcAmp* (null: none)
    void* m_dsDecoder = nullptr;   // IAMAnalogVideoDecoder* (null: none)
    void* m_dsCrossbar = nullptr;  // IAMCrossbar* on the filter itself: its inputs (null: none)
    long m_dsCrossbarOut = -1;     // the crossbar's video decoder output pin
#endif
#ifdef Q_OS_MACOS
    int m_gvusb2Lines = 0;         // GV-USB2 direct: the standard captured last (525 / 625; 0: not known)
#endif
    bool m_present = false;  // the device answered the last time it was asked
    bool m_updating = false; // filling widgets from the device: no writes back
    QList<Control> m_controls;
    QWidget* m_body = nullptr;
    QGridLayout* m_grid = nullptr;
    QLabel* m_status = nullptr;
    QComboBox* m_inputCombo = nullptr;
    QComboBox* m_standardCombo = nullptr;
    QPushButton* m_resetButton = nullptr;
    QTimer* m_timer = nullptr;
    QTimer* m_signalTimer = nullptr;   // the standard watch, panel shown or not
    int m_pendingLines = 0;            // a different standard seen once
    int m_reportedLines = 0;           // the last one announced
    int m_knownLines = 0;              // the device's standard at the last poll
    void watchStandard();
};
