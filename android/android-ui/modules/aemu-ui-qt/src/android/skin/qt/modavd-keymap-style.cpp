// Copyright 2026 ModAVD contributors
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
// http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS,
// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// See the License for the specific language governing permissions and
// limitations under the License.
#include "android/skin/qt/modavd-keymap-style.h"

#include <QColor>
#include <QEvent>
#include <QFont>
#include <QGuiApplication>
#include <QMenu>
#include <QString>
#include <QWidget>

#include "android/lean-title-bar-logic.h"
#include "android/next-title-bar-logic.h"
#include "android/skin/qt/lean-title-bar.h"
#ifdef _WIN32
#include "android/skin/qt/windows-lean-frame.h"
#endif

namespace modavd::keymap {

namespace {

// Named like the manager's stylesheet, so that the two are easy to compare.
QString styleSheet(bool dark) {
    const auto& p = android::lean_title_bar::palette(dark);
    const auto& c = android::next_title_bar::colors(dark);
    QString sheet = QStringLiteral(R"(
QWidget { color: @text; font-family: "@font", "Microsoft YaHei UI"; font-size: 13px; }
QDialog, QWidget#macroTransport { background: @bg; }
QPushButton:checked { color: @accentText; background: @tint; border-color: @accent; }
QToolTip { color: @text; background: @raised; border: 1px solid @line; }

QLabel[role="note"], QLabel[role="heading"] { color: @note; font-size: 12px; }
QLabel[role="heading"] { font-weight: 600; }
QLabel[role="warning"] { color: @accentText; font-size: 12px; }

QPushButton { background: @raised; border: 1px solid @line; border-radius: 7px;
              padding: 0 12px; min-height: 28px; }
QPushButton:hover { background: @hover; }
QPushButton:pressed, QPushButton:open { background: @pressed; }
QPushButton:focus { border-color: @slider; }
QPushButton:disabled { color: @faint; background: transparent; border-color: @soft; }
QPushButton::menu-indicator { image: url(@arrow); width: 12px; height: 12px;
              subcontrol-origin: padding; subcontrol-position: right center; right: 8px; }
QPushButton[menu="true"] { padding-right: 26px; }
QPushButton[role="primary"], QMessageBox QPushButton:default, QInputDialog QPushButton:default {
              background: @accent; border-color: @accent; color: @onAccent; font-weight: 600; }
QPushButton[role="primary"]:hover, QMessageBox QPushButton:default:hover,
QInputDialog QPushButton:default:hover { background: @accentHover; }
QPushButton[role="primary"]:disabled { background: transparent; border-color: @soft; color: @faint; }
QPushButton[role="tonal"] { background: @tint; border-color: transparent; color: @accentText;
              font-weight: 600; }
QPushButton[role="tonal"]:hover { background: @tintHover; }
QPushButton[role="plain"], QPushButton[role="danger"] { background: transparent;
              border-color: transparent; color: @quiet; padding: 0 8px; }
QPushButton[role="danger"] { color: @accentText; }
QPushButton[role="plain"]:hover, QPushButton[role="danger"]:hover { background: @hover; }
QPushButton[role="plain"]:pressed, QPushButton[role="danger"]:pressed { background: @pressed; }
QPushButton[role="plain"]:focus, QPushButton[role="danger"]:focus { border-color: @slider; }
QPushButton[role="tonal"]:disabled, QPushButton[role="plain"]:disabled,
QPushButton[role="danger"]:disabled { background: transparent; border-color: transparent; color: @faint; }

QComboBox, QSpinBox, QLineEdit { background: @raised; border: 1px solid @line; border-radius: 7px;
              padding: 0 10px; min-height: 28px; selection-background-color: @accent;
              selection-color: @onAccent; }
QComboBox:hover, QSpinBox:hover, QLineEdit:hover { border-color: @note; }
QComboBox:focus, QSpinBox:focus, QLineEdit:focus { border-color: @slider; }
QComboBox:disabled, QSpinBox:disabled { color: @faint; background: transparent; border-color: @soft; }
QComboBox::drop-down { border: 0; width: 26px; }
QComboBox::down-arrow { image: url(@arrow); width: 14px; height: 14px; }
QComboBox QAbstractItemView, QListWidget { background: @raised; border: 1px solid @line; outline: 0; }
QComboBox QAbstractItemView { padding: 4px; selection-background-color: @panelHover; selection-color: @text; }
QComboBox QAbstractItemView::item { min-height: 28px; padding: 0 6px; border-radius: 5px; }
QSpinBox::up-button, QSpinBox::down-button { border: 0; background: transparent; width: 20px; }
QSpinBox::up-button:hover, QSpinBox::down-button:hover { background: @hover; }
QSpinBox::up-button { subcontrol-position: top right; border-top-right-radius: 6px; }
QSpinBox::down-button { subcontrol-position: bottom right; border-bottom-right-radius: 6px; }
QSpinBox::up-arrow { image: url(@arrowUp); width: 10px; height: 10px; }
QSpinBox::down-arrow { image: url(@arrow); width: 10px; height: 10px; }

QListWidget { border-radius: 9px; padding: 4px; }
QWidget#macroDetails QPushButton { padding: 0 7px; }
QWidget#macroDetails QSpinBox { padding-left: 6px; padding-right: 18px; }
QListWidget::item { min-height: 30px; padding: 0 8px; border-radius: 6px; }
QListWidget::item:hover { background: @panelHover; }
QListWidget::item:selected { background: @tint; color: @text; }

QCheckBox { spacing: 8px; min-height: 24px; }
QCheckBox:disabled { color: @faint; }
QCheckBox::indicator { width: 16px; height: 16px; border: 1px solid @note; border-radius: 4px;
              background: @raised; }
QCheckBox::indicator:hover, QCheckBox::indicator:focus { border-color: @slider; }
QCheckBox::indicator:checked { background: @slider; border-color: @slider; image: url(:/light/modavd_tick); }
QCheckBox::indicator:disabled { border-color: @line; }

QSlider::groove:horizontal { height: 4px; background: @line; border-radius: 2px; }
QSlider::sub-page:horizontal { background: @slider; border-radius: 2px; }
QSlider::handle:horizontal { background: @slider; width: 14px; margin: -5px 0; border-radius: 7px; }
QSlider::sub-page:horizontal:disabled, QSlider::handle:horizontal:disabled { background: @line; }

QMenu { background: @raised; border: 1px solid @line; border-radius: 9px; padding: 5px; }
QMenu::item { min-height: 28px; padding: 0 24px 0 12px; border-radius: 6px; }
QMenu::item:selected { background: @panelHover; }
QMenu::item:disabled { color: @faint; }
QMenu::separator { height: 1px; margin: 5px 6px; background: @soft; }
QMenu::right-arrow { image: url(@arrowRight); width: 12px; height: 12px; }

QFrame#separator { background: @soft; border: 0; max-height: 1px; min-height: 1px; }
QScrollBar:vertical { width: 8px; background: transparent; margin: 2px 0; }
QScrollBar::handle:vertical { background: @line; border-radius: 4px; min-height: 24px; }
QScrollBar::handle:vertical:hover { background: @note; }
QScrollBar::add-line, QScrollBar::sub-line, QScrollBar::add-page, QScrollBar::sub-page {
              height: 0; background: transparent; }
)");
    const QColor accent(QLatin1String(c.accent));
    const auto rgba = [](QColor color, qreal alpha) {
        return QStringLiteral("rgba(%1, %2, %3, %4)")
                .arg(color.red()).arg(color.green()).arg(color.blue()).arg(alpha);
    };
    const QString icons = QLatin1String(p.iconSet);
    // Longer names first: "@accent" is the start of "@accentText".
    const std::pair<const char*, QString> values[] = {
            {"@onAccent", dark ? QStringLiteral("#22130F") : QStringLiteral("#2B1712")},
            {"@accentHover", dark ? QStringLiteral("#F48272") : QStringLiteral("#EA6452")},
            {"@accentText", QLatin1String(c.accentText)},
            {"@accent", QLatin1String(c.accent)},
            {"@tintHover", rgba(accent, 0.23)},
            {"@tint", rgba(accent, dark ? 0.15 : 0.14)},
            {"@panelHover", QLatin1String(c.panelHover)},
            {"@pressed", QLatin1String(p.divider)},
            {"@hover", QLatin1String(p.pressed)},
            {"@raised", QLatin1String(c.panel)},
            {"@slider", QLatin1String(c.slider)},
            {"@font", QGuiApplication::font().family()},
            {"@faint", rgba(QColor(QLatin1String(p.text)), 0.38)},
            {"@quiet", QLatin1String(c.quiet)},
            {"@note", QLatin1String(c.note)},
            {"@line", QLatin1String(p.divider)},
            {"@soft", QLatin1String(c.panelLine)},
            {"@text", QLatin1String(p.text)},
            {"@bg", QLatin1String(p.background)},
            {"@arrowRight", icons + QStringLiteral("modavd_arrow_right")},
            {"@arrowUp", icons + QStringLiteral("arrow_up")},
            {"@arrow", icons + QStringLiteral("arrow_down")},
    };
    for (const auto& [name, value] : values) {
        sheet.replace(QLatin1String(name), value);
    }
    return sheet;
}

#ifdef _WIN32
void colorCaption(QWidget* window) {
    // Not winId(): on a window that is not there yet it also turns the parent's
    // children into windows of their own, and the parent loses its frame.
    if (const WId native = window->internalWinId()) {
        const bool dark = LeanTitleBar::darkTheme();
        const auto& p = android::lean_title_bar::palette(dark);
        const auto rgb = [](const char* name) {
            return QColor(QLatin1String(name)).rgb() & 0xffffff;
        };
        WindowsLeanFrame::colorCaption(native, dark, rgb(p.background), rgb(p.text));
    }
}

class CaptionPainter final : public QObject {
public:
    using QObject::QObject;

protected:
    bool eventFilter(QObject* watched, QEvent* event) override {
        if (event->type() == QEvent::Show) {
            colorCaption(static_cast<QWidget*>(watched));
        }
        return false;
    }
};
#endif

}  // namespace

void dress(QWidget* window) {
    const bool dark = LeanTitleBar::darkTheme();
    const QString sheet = styleSheet(dark);
    // What a dressed window opens has its sheet already, not its caption.
    if (!window->parentWidget() || window->parentWidget()->styleSheet() != sheet) {
        window->setStyleSheet(sheet);
    }
#ifdef _WIN32
    static constexpr char kDressed[] = "captionPainter";
    if (!window->property(kDressed).toBool()) {
        window->setProperty(kDressed, true);
        window->installEventFilter(new CaptionPainter(window));
    }
#endif
}

void dress(QMenu* menu) {
    menu->setWindowFlags(menu->windowFlags() | Qt::FramelessWindowHint |
                         Qt::NoDropShadowWindowHint);
    menu->setAttribute(Qt::WA_TranslucentBackground);
}

void setRole(QWidget* widget, const char* role) {
    widget->setProperty("role", QLatin1String(role));
}

}  // namespace modavd::keymap
