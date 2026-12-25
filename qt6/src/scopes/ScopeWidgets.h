/*
 * VrecordQt6 scopes - the widgets, laid out as MISRC GUI's panels:
 *
 *  ScopeView        the scope image, or "Popped out - click to return"
 *  ScopeSlot        one place: the picker (Waveform monitor / Vectorscope /
 *                   RGB parade / Video, the picture itself), that choice's
 *                   controls (tbc-analyse's for the scopes), the pop-out
 *                   button and the view; settings kept per slot
 *  ScopeSlotHost    the place a slot lives: pops it out into its own window
 *                   (opened over the slot, movable to any screen, F11 full
 *                   screen) and takes it back when that window closes
 *  ScopeGroupWindow MISRC's Quad: one window, Single / Split / Quad, a slot
 *                   (with its own picker) in each place; the four start as
 *                   waveform monitor, vectorscope, RGB parade and Video
 *  ScopeDock        the Scopes tab under the input preview: a slot, the
 *                   group window button and the feed switch
 *
 * Open pop-outs, the group window, layouts and every slot's choices are
 * remembered (QSettings "scopes/...").
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "ScopeTypes.h"

#include <QImage>
#include <QPointer>
#include <QVector>
#include <QWidget>

class ScopeHub;
class QCheckBox;
class QComboBox;
class QGridLayout;
class QHBoxLayout;
class QLabel;
class QPushButton;
class QToolButton;
class QVBoxLayout;

class ScopeView : public QWidget {
    Q_OBJECT
public:
    explicit ScopeView(QWidget* parent = nullptr);
    void setImage(const QImage& image);
    const QImage& image() const { return m_image; }

signals:
    void geometryChanged();
    void shownChanged(bool shown);

protected:
    void paintEvent(QPaintEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;
    void showEvent(QShowEvent* event) override;
    void hideEvent(QHideEvent* event) override;

private:
    QImage m_image;
};

class ScopeSlot : public QWidget {
    Q_OBJECT
public:
    ScopeSlot(ScopeHub* hub, const QString& id, Scopes::Type defaultType, QWidget* parent = nullptr);
    ~ScopeSlot() override;
    QString id() const { return m_id; }
    const Scopes::Settings& settings() const { return m_settings; }
    void setType(Scopes::Type type);
    // all settings at once (the command line), shown and saved
    void applySettings(const Scopes::Settings& settings);
    void setPoppedOut(bool popped);   // the button returns the slot instead
    ScopeView* view() const { return m_view; }

signals:
    void popOutRequested();
    void returnRequested();

private:
    void buildOptions();
    void changed();                   // save, and draw with the new settings
    void publish();

    ScopeHub* m_hub;
    QString m_id;
    Scopes::Settings m_settings;
    QComboBox* m_picker = nullptr;
    QWidget* m_options = nullptr;
    QHBoxLayout* m_optionsLayout = nullptr;
    QToolButton* m_popButton = nullptr;
    ScopeView* m_view = nullptr;
    bool m_popped = false;
};

class ScopeWindow : public QWidget {
    Q_OBJECT
public:
    ScopeWindow(const QString& settingsGroup, const QString& title);
    void setContent(QWidget* content);
    void restoreOrPlace(const QRect& over);   // saved geometry, or over the slot

signals:
    void closed();

protected:
    void closeEvent(QCloseEvent* event) override;

private:
    QString m_group;
    QVBoxLayout* m_layout;
};

class ScopeSlotHost : public QWidget {
    Q_OBJECT
public:
    ScopeSlotHost(ScopeHub* hub, const QString& id, Scopes::Type defaultType, QWidget* parent = nullptr);
    ~ScopeSlotHost() override;
    ScopeSlot* scopeSlot() const { return m_slot; }
    bool isPoppedOut() const { return m_window != nullptr; }
    void popOut();
    // back from its window; closeWindow false: the window is closing itself
    void restore(bool closeWindow = true);
    void restoreSavedState();   // pop out again if it was at the last close

private:
    QString m_id;
    ScopeSlot* m_slot = nullptr;
    QVBoxLayout* m_layout = nullptr;
    QPushButton* m_placeholder = nullptr;
    QPointer<ScopeWindow> m_window;
};

class ScopeGroupWindow : public QWidget {
    Q_OBJECT
public:
    explicit ScopeGroupWindow(ScopeHub* hub);
    ~ScopeGroupWindow() override;
    void setLayoutMode(int mode);   // 0 Single, 1 Split, 2 Quad
    int layoutMode() const;
    const QVector<ScopeSlotHost*>& hosts() const { return m_hosts; }

signals:
    void closed();

protected:
    void closeEvent(QCloseEvent* event) override;

private:
    QComboBox* m_layoutCombo = nullptr;
    QGridLayout* m_grid = nullptr;
    QVector<ScopeSlotHost*> m_hosts;
};

class ScopeDock : public QWidget {
    Q_OBJECT
public:
    explicit ScopeDock(ScopeHub* hub, QWidget* parent = nullptr);
    ~ScopeDock() override;
    bool scopesEnabled() const;
    void setScopesEnabled(bool on);
    void openGroupWindow();
    void closeGroupWindow();
    ScopeSlotHost* miniHost() const { return m_mini; }
    // the scope places by id: "mini", and "group1".."group4" while the
    // group window is open
    ScopeSlotHost* host(const QString& id) const;
    ScopeGroupWindow* groupWindow() const { return m_group; }
    void restoreSavedWindows();   // pop-outs / group window open at the last close

signals:
    void scopesEnabledChanged(bool on);

private:
    static void migrateGroupDefaults();

    ScopeHub* m_hub;
    QCheckBox* m_enable = nullptr;
    QPushButton* m_groupButton = nullptr;
    QLabel* m_status = nullptr;
    ScopeSlotHost* m_mini = nullptr;
    QPointer<ScopeGroupWindow> m_group;
};
