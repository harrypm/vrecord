/*
 * VrecordQt6 scopes - the widgets (see ScopeWidgets.h).
 *
 * The controls are tbc-analyse's (WaveformMonitorDialog: Range, Phosphor,
 * Intensity; VectorscopeDialog: Graticule, Mode, Field, Scope area,
 * Defocus, Blend colors, Multi-colour, Intensity; MISRC GUI's parade:
 * Channel, Range, Area), shown as MISRC GUI's dropdowns ("Mode: Phosphor")
 * so each scope fits one row under the preview.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "ScopeWidgets.h"

#include "ScopeHub.h"

#include <QAction>
#include <QActionGroup>
#include <QApplication>
#include <QCheckBox>
#include <QCloseEvent>
#include <QComboBox>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QMenu>
#include <QPainter>
#include <QPushButton>
#include <QScreen>
#include <QSettings>
#include <QShortcut>
#include <QSlider>
#include <QStyle>
#include <QToolButton>
#include <QVBoxLayout>

#include <cmath>
#include <functional>

namespace {

// MISRC GUI's dropdown: "Label: Choice" with the choices in its menu
QToolButton* makeChoice(QWidget* parent, const QString& label, const QStringList& items, int current,
                        const QString& toolTip, std::function<void(int)> onSelect) {
    auto* button = new QToolButton(parent);
    button->setPopupMode(QToolButton::InstantPopup);
    button->setToolButtonStyle(Qt::ToolButtonTextOnly);
    button->setToolTip(toolTip);
    auto* menu = new QMenu(button);
    auto* group = new QActionGroup(menu);
    group->setExclusive(true);
    const auto caption = [label](const QString& item) { return label.isEmpty() ? item : QStringLiteral("%1: %2").arg(label, item); };
    for (int i = 0; i < items.size(); ++i) {
        QAction* action = menu->addAction(items.at(i));
        action->setCheckable(true);
        action->setChecked(i == current);
        group->addAction(action);
        QObject::connect(action, &QAction::triggered, button, [button, caption, item = items.at(i), i, onSelect] {
            button->setText(caption(item));
            onSelect(i);
        });
    }
    button->setMenu(menu);
    button->setText(caption(items.value(qBound(0, current, items.size() - 1))));
    return button;
}

QToolButton* makeToggle(QWidget* parent, const QString& text, bool on, const QString& toolTip, std::function<void(bool)> onToggle) {
    auto* button = new QToolButton(parent);
    button->setCheckable(true);
    button->setChecked(on);
    button->setText(text);
    button->setToolTip(toolTip);
    QObject::connect(button, &QToolButton::toggled, button, [onToggle](bool checked) { onToggle(checked); });
    return button;
}

QString settingsGroup(const QString& id) {
    return QStringLiteral("scopes/%1").arg(id);
}

}  // namespace

// ------------------------------------------------------------------ ScopeView

ScopeView::ScopeView(QWidget* parent) : QWidget(parent) {
    setMinimumSize(160, 110);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    setAttribute(Qt::WA_OpaquePaintEvent);
}

void ScopeView::setImage(const QImage& image) {
    m_image = image;
    update();
}

void ScopeView::paintEvent(QPaintEvent*) {
    QPainter painter(this);
    painter.fillRect(rect(), Qt::black);
    if (m_image.isNull()) {
        return;
    }
    // drawn at this size by the render thread; while a resize is under way,
    // the last one fitted in
    QSize shown = m_image.size();
    if (shown.width() > width() || shown.height() > height()) {
        shown.scale(size(), Qt::KeepAspectRatio);
        painter.setRenderHint(QPainter::SmoothPixmapTransform);
    }
    const QRect target(QPoint((width() - shown.width()) / 2, (height() - shown.height()) / 2), shown);
    painter.drawImage(target, m_image);
}

void ScopeView::resizeEvent(QResizeEvent* event) {
    QWidget::resizeEvent(event);
    emit geometryChanged();
}

void ScopeView::showEvent(QShowEvent* event) {
    QWidget::showEvent(event);
    emit shownChanged(true);
}

void ScopeView::hideEvent(QHideEvent* event) {
    QWidget::hideEvent(event);
    emit shownChanged(false);
}

// ------------------------------------------------------------------ ScopeSlot

ScopeSlot::ScopeSlot(ScopeHub* hub, const QString& id, Scopes::Type defaultType, QWidget* parent)
    : QWidget(parent), m_hub(hub), m_id(id) {
    m_settings.type = defaultType;
    m_settings.load(settingsGroup(id));
    // the dropdowns show their choice as text ("Range: Active video"); no
    // menu arrow drawn into the box (harrypm 2026-12-09: "get rid")
    setStyleSheet(QStringLiteral("QToolButton::menu-indicator { image: none; width: 0px; }"));

    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(3);

    auto* header = new QHBoxLayout();
    header->setSpacing(4);
    m_picker = new QComboBox(this);
    m_picker->addItems(Scopes::typeNames());
    m_picker->setCurrentIndex(int(m_settings.type));
    m_picker->setToolTip(QStringLiteral("What this place shows: a scope, or the picture itself (Video)"));
    header->addWidget(m_picker);

    m_options = new QWidget(this);
    m_optionsLayout = new QHBoxLayout(m_options);
    m_optionsLayout->setContentsMargins(0, 0, 0, 0);
    m_optionsLayout->setSpacing(4);
    header->addWidget(m_options, 1);

    // icon only (the name is the tooltip)
    m_popButton = new QToolButton(this);
    m_popButton->setIcon(style()->standardIcon(QStyle::SP_TitleBarMaxButton));
    m_popButton->setFixedSize(28, 24);
    m_popButton->setToolTip(QStringLiteral("Pop out: in its own window (move it to any screen, F11 full screen)"));
    header->addWidget(m_popButton);
    layout->addLayout(header);

    m_view = new ScopeView(this);
    layout->addWidget(m_view, 1);

    connect(m_picker, &QComboBox::activated, this, [this](int index) { setType(Scopes::Type(index)); });
    connect(m_popButton, &QToolButton::clicked, this, [this] {
        if (m_popped) {
            emit returnRequested();
        } else {
            emit popOutRequested();
        }
    });
    connect(m_view, &ScopeView::geometryChanged, this, &ScopeSlot::publish);
    connect(m_view, &ScopeView::shownChanged, this, &ScopeSlot::publish);
    buildOptions();
}

ScopeSlot::~ScopeSlot() {
    if (m_hub) {
        m_hub->removeView(m_view);
    }
}

void ScopeSlot::setType(Scopes::Type type) {
    m_settings.type = type;
    if (m_picker->currentIndex() != int(type)) {
        m_picker->setCurrentIndex(int(type));
    }
    buildOptions();
    changed();
}

void ScopeSlot::applySettings(const Scopes::Settings& settings) {
    m_settings = settings;
    m_picker->setCurrentIndex(int(m_settings.type));
    buildOptions();
    changed();
}

void ScopeSlot::setPoppedOut(bool popped) {
    m_popped = popped;
    m_popButton->setIcon(style()->standardIcon(popped ? QStyle::SP_TitleBarNormalButton : QStyle::SP_TitleBarMaxButton));
    m_popButton->setToolTip(popped ? QStringLiteral("Return: put it back where it came from")
                                   : QStringLiteral("Pop out: in its own window (move it to any screen, F11 full screen)"));
}

void ScopeSlot::changed() {
    m_settings.save(settingsGroup(m_id));
    publish();
}

void ScopeSlot::publish() {
    if (!m_hub) {
        return;
    }
    m_settings.palette = palette();
    m_hub->setView(m_view, m_settings, m_view->size(), m_view->isVisible());
}

void ScopeSlot::buildOptions() {
    while (QLayoutItem* item = m_optionsLayout->takeAt(0)) {
        if (QWidget* widget = item->widget()) {
            widget->deleteLater();
        }
        delete item;
    }
    QWidget* p = m_options;
    switch (m_settings.type) {
    case Scopes::Type::Waveform: {
        m_optionsLayout->addWidget(makeChoice(p, QStringLiteral("Range"), {QStringLiteral("Active video"), QStringLiteral("Whole line")},
                                              m_settings.wfmWholeLine ? 1 : 0,
                                              QStringLiteral("Active video: accumulate only the visible portion of each line (blanking excluded).\n"
                                                             "Whole line: every sample the capture delivers."),
                                              [this](int i) { m_settings.wfmWholeLine = i == 1; changed(); }));
        m_optionsLayout->addWidget(makeChoice(p, QStringLiteral("Units"), {QStringLiteral("IRE"), QStringLiteral("mV")},
                                              m_settings.wfmMillivolts ? 1 : 0, QStringLiteral("Amplitude axis in IRE or millivolts"),
                                              [this](int i) { m_settings.wfmMillivolts = i == 1; changed(); }));
        m_optionsLayout->addWidget(makeToggle(p, QStringLiteral("Phosphor"), m_settings.wfmPhosphor,
                                              QStringLiteral("Display green trace on black background, emulating a classic analogue "
                                                             "oscilloscope phosphor screen."),
                                              [this](bool on) { m_settings.wfmPhosphor = on; changed(); }));
        auto* slider = new QSlider(Qt::Horizontal, p);
        slider->setRange(1, 100);   // gain 0.1-10.0 (tbc-analyse: divide by 10)
        slider->setValue(int(std::lround(m_settings.wfmGain * 10.0)));
        slider->setFixedWidth(90);
        slider->setToolTip(QStringLiteral("Intensity gain - higher values brighten sparse signals and reach saturation sooner; "
                                          "lower values reduce saturation in uniform scenes."));
        auto* value = new QLabel(QString::number(m_settings.wfmGain, 'f', 1) + QString::fromUtf8("×"), p);
        value->setMinimumWidth(34);
        connect(slider, &QSlider::valueChanged, this, [this, value](int v) {
            m_settings.wfmGain = v / 10.0;
            value->setText(QString::number(m_settings.wfmGain, 'f', 1) + QString::fromUtf8("×"));
            changed();
        });
        m_optionsLayout->addWidget(new QLabel(QStringLiteral("Intensity"), p));
        m_optionsLayout->addWidget(slider);
        m_optionsLayout->addWidget(value);
        break;
    }
    case Scopes::Type::Vectorscope: {
        m_optionsLayout->addWidget(makeChoice(p, QStringLiteral("Graticule"),
                                              {QStringLiteral("None"), QStringLiteral("75% bars"), QStringLiteral("100% bars"), QStringLiteral("Both")},
                                              m_settings.vecGraticule, QStringLiteral("Colour-bar targets: 75%, 100% or both sets"),
                                              [this](int i) { m_settings.vecGraticule = i; changed(); }));
        m_optionsLayout->addWidget(makeChoice(p, QStringLiteral("Mode"), {QStringLiteral("Point plot"), QStringLiteral("Density plot")},
                                              m_settings.vecDensity ? 1 : 0, QStringLiteral("Point plot or density plot"),
                                              [this](int i) { m_settings.vecDensity = i == 1; changed(); }));
        // the rest of tbc-analyse's Basic page, in one menu
        auto* view = new QToolButton(p);
        view->setText(QStringLiteral("View"));
        view->setPopupMode(QToolButton::InstantPopup);
        view->setToolTip(QStringLiteral("Field, scope area, defocus, blend colors, multi-colour"));
        auto* menu = new QMenu(view);
        QMenu* fieldMenu = menu->addMenu(QStringLiteral("Field"));
        auto* fieldGroup = new QActionGroup(fieldMenu);
        const QStringList fields{QStringLiteral("All"), QStringLiteral("Field 1"), QStringLiteral("Field 2")};
        for (int i = 0; i < fields.size(); ++i) {
            QAction* action = fieldMenu->addAction(fields.at(i));
            action->setCheckable(true);
            action->setChecked(m_settings.vecField == i);
            fieldGroup->addAction(action);
            connect(action, &QAction::triggered, this, [this, i] { m_settings.vecField = i; changed(); });
        }
        QMenu* areaMenu = menu->addMenu(QStringLiteral("Scope area"));
        auto* areaGroup = new QActionGroup(areaMenu);
        const QStringList areas{QStringLiteral("Active video"), QStringLiteral("Full frame")};
        for (int i = 0; i < areas.size(); ++i) {
            QAction* action = areaMenu->addAction(areas.at(i));
            action->setCheckable(true);
            action->setChecked(m_settings.vecFullArea == (i == 1));
            areaGroup->addAction(action);
            connect(action, &QAction::triggered, this, [this, i] { m_settings.vecFullArea = i == 1; changed(); });
        }
        menu->addSeparator();
        const auto addCheck = [this, menu](const QString& text, const QString& tip, bool on, std::function<void(bool)> set) {
            QAction* action = menu->addAction(text);
            action->setCheckable(true);
            action->setChecked(on);
            action->setToolTip(tip);
            connect(action, &QAction::toggled, this, [this, set](bool checked) { set(checked); changed(); });
        };
        menu->setToolTipsVisible(true);
        addCheck(QStringLiteral("Defocus"), QStringLiteral("Blur the display to make small points more visible"), m_settings.vecDefocus,
                 [this](bool on) { m_settings.vecDefocus = on; });
        addCheck(QStringLiteral("Blend colors"), QStringLiteral("Blend overlapping data points"), m_settings.vecBlend,
                 [this](bool on) { m_settings.vecBlend = on; });
        addCheck(QStringLiteral("Multi-colour"),
                 QStringLiteral("Colourise each point by its U/V position on the scope (BT.601 inverse matrix), so the trace hue "
                                "matches the graticule target boxes. Independent of Blend colors."),
                 m_settings.vecMultiColour, [this](bool on) { m_settings.vecMultiColour = on; });
        view->setMenu(menu);
        m_optionsLayout->addWidget(view);
        auto* slider = new QSlider(Qt::Horizontal, p);
        slider->setRange(1, 10);
        slider->setValue(m_settings.vecIntensity);
        slider->setFixedWidth(80);
        slider->setToolTip(QStringLiteral("Trace brightness for point and density plots"));
        connect(slider, &QSlider::valueChanged, this, [this](int v) { m_settings.vecIntensity = v; changed(); });
        m_optionsLayout->addWidget(new QLabel(QStringLiteral("Intensity"), p));
        m_optionsLayout->addWidget(slider);
        break;
    }
    case Scopes::Type::RgbParade:
        m_optionsLayout->addWidget(makeChoice(p, QStringLiteral("Channel"),
                                              {QStringLiteral("RGB"), QStringLiteral("R"), QStringLiteral("G"), QStringLiteral("B"), QStringLiteral("W")},
                                              m_settings.paradeChannel, QStringLiteral("R, G and B side by side, or one of them; W = luma"),
                                              [this](int i) { m_settings.paradeChannel = i; changed(); }));
        m_optionsLayout->addWidget(makeChoice(p, QStringLiteral("Range"), {QStringLiteral("8-bit"), QStringLiteral("10-bit")},
                                              m_settings.parade10bit ? 1 : 0,
                                              QStringLiteral("Code scale: 8-bit 0-255 (legal 16-235) or 10-bit 0-1023 (legal 64-940)"),
                                              [this](int i) { m_settings.parade10bit = i == 1; changed(); }));
        m_optionsLayout->addWidget(makeChoice(p, QStringLiteral("Area"), {QStringLiteral("Active"), QStringLiteral("Full")},
                                              m_settings.paradeFullArea ? 1 : 0,
                                              QStringLiteral("Active: the active picture samples; Full: every sample"),
                                              [this](int i) { m_settings.paradeFullArea = i == 1; changed(); }));
        break;
    case Scopes::Type::Video:
        m_optionsLayout->addWidget(makeChoice(p, QStringLiteral("Field"), {QStringLiteral("All"), QStringLiteral("Field 1"), QStringLiteral("Field 2")},
                                              m_settings.videoField,
                                              QStringLiteral("All: the whole frame.\n"
                                                             "Field 1 / Field 2: only that field's lines, each shown twice. A fault in one field, "
                                                             "such as one dirty video head, stands out."),
                                              [this](int i) { m_settings.videoField = i; changed(); }));
        break;
    }
    m_optionsLayout->addStretch(1);
}

// ---------------------------------------------------------------- ScopeWindow

ScopeWindow::ScopeWindow(const QString& settingsGroup, const QString& title)
    : QWidget(nullptr, Qt::Window), m_group(settingsGroup) {
    setAttribute(Qt::WA_DeleteOnClose);
    // closing the main window ends vrecord also while scope windows are open
    setAttribute(Qt::WA_QuitOnClose, false);
    setWindowTitle(title);
    m_layout = new QVBoxLayout(this);
    m_layout->setContentsMargins(6, 6, 6, 6);
    // F11 full screen on the screen it is on (MISRC GUI's pop-outs); Esc back
    auto* full = new QShortcut(QKeySequence(Qt::Key_F11), this);
    connect(full, &QShortcut::activated, this, [this] { isFullScreen() ? showNormal() : showFullScreen(); });
    auto* esc = new QShortcut(QKeySequence(Qt::Key_Escape), this);
    connect(esc, &QShortcut::activated, this, [this] {
        if (isFullScreen()) {
            showNormal();
        }
    });
}

void ScopeWindow::setContent(QWidget* content) {
    m_layout->addWidget(content);
    content->show();
}

void ScopeWindow::restoreOrPlace(const QRect& over) {
    const QByteArray saved = QSettings().value(m_group + QStringLiteral("/window")).toByteArray();
    if (!saved.isEmpty() && restoreGeometry(saved)) {
        return;
    }
    // first time: over the place it came from, at least a usable size
    QRect place = over;
    place.setSize(place.size().expandedTo(QSize(640, 420)));
    setGeometry(place);
}

void ScopeWindow::closeEvent(QCloseEvent* event) {
    QSettings().setValue(m_group + QStringLiteral("/window"), saveGeometry());
    emit closed();
    QWidget::closeEvent(event);
}

// -------------------------------------------------------------- ScopeSlotHost

ScopeSlotHost::ScopeSlotHost(ScopeHub* hub, const QString& id, Scopes::Type defaultType, QWidget* parent)
    : QWidget(parent), m_id(id) {
    m_layout = new QVBoxLayout(this);
    m_layout->setContentsMargins(0, 0, 0, 0);
    m_slot = new ScopeSlot(hub, id, defaultType, this);
    m_layout->addWidget(m_slot);
    m_placeholder = new QPushButton(QStringLiteral("Popped out - click to return"), this);
    m_placeholder->setFlat(true);
    m_placeholder->setMinimumHeight(60);
    m_placeholder->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    m_placeholder->hide();
    m_layout->addWidget(m_placeholder);
    connect(m_placeholder, &QPushButton::clicked, this, [this] { restore(); });
    connect(m_slot, &ScopeSlot::popOutRequested, this, &ScopeSlotHost::popOut);
    connect(m_slot, &ScopeSlot::returnRequested, this, [this] { restore(); });
}

ScopeSlotHost::~ScopeSlotHost() {
    // the application closes: a popped-out scope stays popped out next time
    if (m_window) {
        m_window->disconnect(this);
        QSettings().setValue(QStringLiteral("scopes/%1/window").arg(m_id), m_window->saveGeometry());
        delete m_window.data();   // with the slot in it
    }
}

void ScopeSlotHost::popOut() {
    if (m_window) {
        m_window->raise();
        m_window->activateWindow();
        return;
    }
    const QRect over(mapToGlobal(QPoint(0, 0)), size());
    m_window = new ScopeWindow(QStringLiteral("scopes/%1").arg(m_id),
                               QStringLiteral("Vrecord - %1").arg(Scopes::typeName(m_slot->settings().type)));
    m_layout->removeWidget(m_slot);
    m_window->setContent(m_slot);
    m_slot->setPoppedOut(true);
    m_placeholder->show();
    m_window->restoreOrPlace(over);
    connect(m_window, &ScopeWindow::closed, this, [this] { restore(false); });
    m_window->show();
    QSettings().setValue(QStringLiteral("scopes/%1/poppedOut").arg(m_id), true);
}

void ScopeSlotHost::restore(bool closeWindow) {
    if (!m_window) {
        return;
    }
    ScopeWindow* window = m_window;
    m_window = nullptr;
    window->disconnect(this);
    m_placeholder->hide();
    m_layout->insertWidget(0, m_slot);   // back from the window
    m_slot->setPoppedOut(false);
    m_slot->show();
    if (closeWindow) {
        window->close();   // the Return button / the placeholder
    }
    QSettings().setValue(QStringLiteral("scopes/%1/poppedOut").arg(m_id), false);
}

void ScopeSlotHost::restoreSavedState() {
    if (QSettings().value(QStringLiteral("scopes/%1/poppedOut").arg(m_id), false).toBool()) {
        popOut();
    }
}

// ----------------------------------------------------------- ScopeGroupWindow

ScopeGroupWindow::ScopeGroupWindow(ScopeHub* hub) : QWidget(nullptr, Qt::Window) {
    setWindowTitle(QStringLiteral("Vrecord - scopes"));
    setAttribute(Qt::WA_QuitOnClose, false);
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(6, 6, 6, 6);
    auto* header = new QHBoxLayout();
    header->addWidget(new QLabel(QStringLiteral("Layout"), this));
    m_layoutCombo = new QComboBox(this);
    m_layoutCombo->addItems({QStringLiteral("Single"), QStringLiteral("Split"), QStringLiteral("Quad")});
    m_layoutCombo->setToolTip(QStringLiteral("Single: one place. Split: two side by side. Quad: four, 2 x 2. Each place has its own picker."));
    header->addWidget(m_layoutCombo);
    header->addStretch(1);
    header->addWidget(new QLabel(QStringLiteral("F11: full screen"), this));
    layout->addLayout(header);
    m_grid = new QGridLayout();
    m_grid->setSpacing(6);
    layout->addLayout(m_grid, 1);

    // MISRC GUI's Quad: each place has its own picker; new places start as
    // the three scopes and the picture (Scopes::groupDefaultType)
    for (int i = 0; i < 4; ++i) {
        m_hosts.push_back(new ScopeSlotHost(hub, QStringLiteral("group%1").arg(i + 1), Scopes::groupDefaultType(i + 1), this));
    }

    QSettings settings;
    const QByteArray geometry = settings.value(QStringLiteral("scopes/group/geometry")).toByteArray();
    if (geometry.isEmpty() || !restoreGeometry(geometry)) {
        resize(1280, 760);
    }
    const int mode = qBound(0, settings.value(QStringLiteral("scopes/group/layout"), 2).toInt(), 2);
    m_layoutCombo->setCurrentIndex(mode);
    setLayoutMode(mode);
    connect(m_layoutCombo, &QComboBox::activated, this, [this](int index) {
        setLayoutMode(index);
        QSettings().setValue(QStringLiteral("scopes/group/layout"), index);
    });

    auto* full = new QShortcut(QKeySequence(Qt::Key_F11), this);
    connect(full, &QShortcut::activated, this, [this] { isFullScreen() ? showNormal() : showFullScreen(); });
    auto* esc = new QShortcut(QKeySequence(Qt::Key_Escape), this);
    connect(esc, &QShortcut::activated, this, [this] {
        if (isFullScreen()) {
            showNormal();
        }
    });
    for (ScopeSlotHost* host : std::as_const(m_hosts)) {
        host->restoreSavedState();
    }
}

ScopeGroupWindow::~ScopeGroupWindow() {
    QSettings().setValue(QStringLiteral("scopes/group/geometry"), saveGeometry());
}

int ScopeGroupWindow::layoutMode() const {
    return m_layoutCombo->currentIndex();
}

void ScopeGroupWindow::setLayoutMode(int mode) {
    if (m_layoutCombo->currentIndex() != mode) {
        m_layoutCombo->setCurrentIndex(mode);
    }
    for (ScopeSlotHost* host : std::as_const(m_hosts)) {
        m_grid->removeWidget(host);
        host->hide();
    }
    const int count = mode == 0 ? 1 : mode == 1 ? 2 : 4;
    for (int i = 0; i < count; ++i) {
        const int row = mode == 2 ? i / 2 : 0;
        const int column = mode == 2 ? i % 2 : i;
        m_grid->addWidget(m_hosts[i], row, column);
        m_hosts[i]->show();
    }
    for (int r = 0; r < 2; ++r) {
        m_grid->setRowStretch(r, r < (mode == 2 ? 2 : 1) ? 1 : 0);
    }
    for (int c = 0; c < 2; ++c) {
        m_grid->setColumnStretch(c, c < (mode == 0 ? 1 : 2) ? 1 : 0);
    }
}

void ScopeGroupWindow::closeEvent(QCloseEvent* event) {
    QSettings().setValue(QStringLiteral("scopes/group/geometry"), saveGeometry());
    emit closed();
    QWidget::closeEvent(event);
}

// ------------------------------------------------------------------ ScopeDock

ScopeDock::ScopeDock(ScopeHub* hub, QWidget* parent) : QWidget(parent), m_hub(hub) {
    migrateGroupDefaults();
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(4, 4, 4, 4);
    layout->setSpacing(4);
    auto* top = new QHBoxLayout();
    m_enable = new QCheckBox(QStringLiteral("Scopes on"), this);
    m_enable->setToolTip(QStringLiteral("Feed the scopes: the live preview also sends the input's unscaled picture to them.\n"
                                        "Turning this on or off restarts a running preview."));
    m_enable->setChecked(QSettings().value(QStringLiteral("scopes/enabled"), true).toBool());
    m_enable->setProperty("cliAction", QStringLiteral("scope-settings"));
    top->addWidget(m_enable);
    m_groupButton = new QPushButton(QStringLiteral("Group window"), this);
    m_groupButton->setProperty("cliAction", QStringLiteral("scope-settings"));
    m_groupButton->setToolTip(QStringLiteral("The scopes and the picture in one window: Single, Split or Quad, a picker in each place (F11 full screen)"));
    top->addWidget(m_groupButton);
    m_status = new QLabel(hub->status(), this);
    m_status->setStyleSheet(QStringLiteral("color: palette(mid);"));
    top->addWidget(m_status, 1);
    layout->addLayout(top);
    // the room under the picture; pop it out or use the group window for a full-size scope
    m_mini = new ScopeSlotHost(hub, QStringLiteral("mini"), Scopes::Type::Waveform, this);
    layout->addWidget(m_mini, 1);

    connect(hub, &ScopeHub::statusChanged, m_status, &QLabel::setText);
    connect(m_groupButton, &QPushButton::clicked, this, &ScopeDock::openGroupWindow);
    connect(m_enable, &QCheckBox::toggled, this, [this](bool on) {
        QSettings().setValue(QStringLiteral("scopes/enabled"), on);
        emit scopesEnabledChanged(on);
    });
}

// Before the picker had Video, the group window's fourth place started as a
// second waveform monitor. Once, a saved fourth place that is still a
// waveform monitor while another place shows one too becomes the picture
// (its waveform settings stay saved for the picker).
void ScopeDock::migrateGroupDefaults() {
    QSettings settings;
    const QString done = QStringLiteral("scopes/group/videoPlace");
    if (settings.value(done, false).toBool()) {
        return;
    }
    settings.setValue(done, true);
    const QString fourth = QStringLiteral("scopes/group4/type");
    if (!settings.contains(fourth) || settings.value(fourth).toInt() != int(Scopes::Type::Waveform)) {
        return;
    }
    for (int place = 1; place <= 3; ++place) {
        const int type = settings.value(QStringLiteral("scopes/group%1/type").arg(place), int(Scopes::groupDefaultType(place))).toInt();
        if (type == int(Scopes::Type::Waveform)) {
            settings.setValue(fourth, int(Scopes::Type::Video));
            return;
        }
    }
}

ScopeDock::~ScopeDock() {
    if (m_group) {
        // the application closes with it open: open again next time
        m_group->disconnect(this);
        QSettings().setValue(QStringLiteral("scopes/group/open"), true);
        delete m_group.data();
    }
}

bool ScopeDock::scopesEnabled() const {
    return m_enable->isChecked();
}

void ScopeDock::setScopesEnabled(bool on) {
    m_enable->setChecked(on);
}

void ScopeDock::openGroupWindow() {
    if (!m_group) {
        m_group = new ScopeGroupWindow(m_hub);
        m_group->setAttribute(Qt::WA_DeleteOnClose);
        connect(m_group, &ScopeGroupWindow::closed, this, [] { QSettings().setValue(QStringLiteral("scopes/group/open"), false); });
    }
    QSettings().setValue(QStringLiteral("scopes/group/open"), true);
    m_group->show();
    m_group->raise();
    m_group->activateWindow();
}

void ScopeDock::closeGroupWindow() {
    if (m_group) {
        m_group->close();
    }
}

ScopeSlotHost* ScopeDock::host(const QString& id) const {
    if (id == QStringLiteral("mini")) {
        return m_mini;
    }
    if (m_group) {
        for (ScopeSlotHost* candidate : m_group->hosts()) {
            if (candidate->scopeSlot()->id() == id) {
                return candidate;
            }
        }
    }
    return nullptr;
}

void ScopeDock::restoreSavedWindows() {
    m_mini->restoreSavedState();
    if (QSettings().value(QStringLiteral("scopes/group/open"), false).toBool()) {
        openGroupWindow();
    }
}
