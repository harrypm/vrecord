#pragma once

// OBS-style device controls for the UVC tab: every control the capture
// device exposes (V4L2 on Linux: brightness, contrast, saturation, hue,
// sharpness, white balance, exposure ...), its inputs, its video standard
// and the live signal status. Changes apply at once, also while a preview or
// recording streams from the device (another process may own the stream: a
// V4L2 device takes control changes from any open handle).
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

signals:
    void message(const QString& text);   // for the activity log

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
};
