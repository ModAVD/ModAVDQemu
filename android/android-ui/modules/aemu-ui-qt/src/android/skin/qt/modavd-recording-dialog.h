// Copyright 2026 ModAVD contributors. SPDX-License-Identifier: Apache-2.0
#pragma once
#include "android/skin/qt/lean-title-bar.h"
#include "android/skin/qt/modavd-keymap-save.h"
#include "android/skin/qt/modavd-keymap-style.h"
#include "android/skin/qt/emulator-qt-window.h"

#include <QComboBox>
#include <QDateTime>
#include <QDialog>
#include <QFormLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QSpinBox>
#include <QUuid>
#include <QVBoxLayout>

namespace modavd::keymap {

// The window owns the unsaved gesture, including when the panel is dismissed
// or a revision conflict requires reopening the library.
class RecordingDialog final : public QDialog {
public:
    RecordingDialog(QWidget* parent, EmulatorQtWindow* window) : QDialog(parent), mWindow(window) {
        setAttribute(Qt::WA_DeleteOnClose);
        setWindowTitle(leanText("Operation recordings", "操作录制"));
        setMinimumWidth(420);
        dress(this);
        auto* layout = new QVBoxLayout(this);
        auto* form = new QFormLayout;
        layout->addLayout(form);
        form->addRow(leanText("Recording", "录制脚本"), mList);
        form->addRow(leanText("Name", "名称"), mName);
        mName->setMaxLength(256);  // The manager counts Unicode code points.
        form->addRow(leanText("Speed", "回放速度"), mSpeed);
        for (double speed : {.5, 1., 1.5, 2., 3., 4.})
            mSpeed->addItem(QString::number(speed) + QStringLiteral("×"), speed);
        form->addRow(leanText("Stop", "停止条件"), mMode);
        mMode->addItem(leanText("After repetitions", "按次数"), "count");
        mMode->addItem(leanText("After duration", "按时长"), "duration");
        mMode->addItem(leanText("Manually", "手动停止"), "manual");
        mCount->setRange(1, 10000);
        mDuration->setRange(1, 86400000);
        mInterval->setRange(20, 60000);
        form->addRow(leanText("Repetitions", "回放次数"), mCount);
        form->addRow(leanText("Duration (ms)", "总时长（毫秒）"), mDuration);
        form->addRow(leanText("Interval (ms)", "间隔（毫秒）"), mInterval);
        connect(mMode, &QComboBox::currentIndexChanged, this, [this, form](int index) {
            form->setRowVisible(mCount, index == 0);
            form->setRowVisible(mDuration, index == 1);
        });
        mMode->setCurrentIndex(-1);
        mMode->setCurrentIndex(0);
        layout->addWidget(mInfo);
        mInfo->setTextFormat(Qt::PlainText);
        mInfo->setWordWrap(true);
        setRole(mInfo, "note");
        auto* actions = new QHBoxLayout;
        layout->addLayout(actions);
        auto button = [&](const QString& label, const char* role, auto handler) {
            auto* b = new QPushButton(label);
            setRole(b, role);
            actions->addWidget(b);
            connect(b, &QPushButton::clicked, this, handler);
            return b;
        };
        mRecord = button(leanText("Record", "开始录制"), "tonal", [this] { launch({}); });
        actions->addStretch();
        mDelete = button(leanText("Delete", "删除"), "danger", [this] {
            if (QMessageBox::question(this, windowTitle(),
                    leanText("Delete this recording?", "删除这条录制？"),
                    QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes) return;
            if (draftSelected()) {
                if (auto* host = mWindow->recordingHost()) host->recording().discard();
                populate(mLibrary);
            } else write(true);
        });
        mSave = button(leanText("Save", "保存"), "tonal", [this] { write(false); });
        mPlay = button(leanText("Play", "回放"), "primary", [this] { launch(selected()); });
        connect(mList, &QComboBox::currentIndexChanged, this, [this] { select(); });
        setEnabled(false);
        mInfo->setText(leanText("Loading recordings", "正在读取录制"));
        recordingLibrary(this, {}, [this](QJsonObject lib, QString error) {
            if (error.isEmpty()) populate(lib);
            else {
                setEnabled(true);
                for (auto* b : {mRecord, mPlay, mSave, mDelete}) b->setEnabled(false);
                mInfo->setText(error);
            }
        });
    }

private:
    bool draftSelected() const { return mList->currentIndex() >= 0 && mList->currentData().toInt() < 0; }
    void populate(QJsonObject lib, const QString& focus = {}) {
        mLibrary = lib;
        setEnabled(true);
        auto* host = mWindow->recordingHost();
        if (!host) { reject(); return; }
        const auto& draft = host->recording().draft();
        mList->blockSignals(true);
        mList->clear();
        mRecord->setEnabled(draft.isEmpty() && lib["recordings"].toArray().size() < 128);
        if (!draft.isEmpty()) mList->addItem(leanText("Unsaved recording", "未保存的录制"), -1);
        const auto list = lib["recordings"].toArray();
        for (int i = 0; i < list.size(); ++i) {
            auto item = list[i].toObject();
            mList->addItem(item["name"].toString(), i);
            if (item["id"].toString() == focus) mList->setCurrentIndex(mList->count() - 1);
        }
        mList->blockSignals(false);
        select();
    }
    void select() {
        const bool enabled = mList->currentIndex() >= 0;
        for (auto* b : {mPlay, mSave, mDelete}) b->setEnabled(enabled);
        for (QWidget* w : QList<QWidget*>{mName, mSpeed, mMode, mInterval, mDuration, mCount})
            w->setEnabled(enabled);
        if (!enabled) {
            mName->clear();
            mSpeed->setCurrentIndex(1);
            mInterval->setValue(500);
            mInfo->setText(leanText("Record taps, swipes and navigation in the Android window.",
                                    "在安卓画面上录制点按、滑动和导航操作"));
            return;
        }
        auto* host = mWindow->recordingHost();
        if (!host) { reject(); return; }
        if (draftSelected()) {
            mItem = host->recording().draft();
            mItem["id"] = QUuid::createUuid().toString(QUuid::WithoutBraces);
            if (!mItem.contains("name"))
                mItem["name"] = QDateTime::currentDateTime().toString("yyyy-MM-dd HH-mm-ss");
        } else mItem = mLibrary["recordings"].toArray().at(mList->currentData().toInt()).toObject();
        mName->setText(mItem["name"].toString());
        const auto p = mItem["playback"].toObject();
        const auto speed = p["speed"].toDouble();
        if (mSpeed->findData(speed) < 0)
            mSpeed->addItem(QString::number(speed) + QStringLiteral("×"), speed);
        mSpeed->setCurrentIndex(mSpeed->findData(speed));
        mMode->setCurrentIndex(mMode->findData(p["loopMode"].toString()));
        mCount->setValue(p["loopCount"].toInt(1));
        mDuration->setValue(p["loopDurationMs"].toInt(10000));
        mInterval->setValue(p["loopIntervalMs"].toInt());
        const auto events = mItem["events"].toArray();
        auto summary = leanText("%1 events · %2 ms", "%1 个事件 · %2 毫秒")
                .arg(events.size()).arg(events.last().toObject()["atMs"].toInt());
        if (draftSelected() && host->recording().limited())
            summary += leanText(" · Recording limit reached", " · 已达到录制上限");
        if (mLibrary["recordings"].toArray().size() >= 128)
            summary += leanText(" · Library full (128)", " · 录制库已满（128 条）");
        mInfo->setText(summary);
    }
    QJsonObject selected() const {
        QJsonObject item = mItem;
        item["name"] = mName->text().trimmed();
        QJsonObject p{{"speed", mSpeed->currentData().toDouble()},
                      {"loopMode", mMode->currentData().toString()}, {"loopIntervalMs", mInterval->value()}};
        if (mMode->currentIndex() == 0) p["loopCount"] = mCount->value();
        if (mMode->currentIndex() == 1) p["loopDurationMs"] = mDuration->value();
        item["playback"] = p;
        return item;
    }
    void write(bool remove) {
        auto library = mLibrary;
        auto items = library["recordings"].toArray();
        const auto index = mList->currentData().toInt();
        const auto item = selected();
        if (remove) items.removeAt(index);
        else if (index < 0) items.append(item);
        else items.replace(index, item);
        library["recordings"] = items;
        setEnabled(false);
        recordingLibrary(this, library, [this, index, item](QJsonObject lib, QString error) {
            setEnabled(true);
            if (!error.isEmpty()) { mInfo->setText(error); return; }
            if (index < 0 && mWindow->recordingHost()) mWindow->recordingHost()->recording().discard();
            populate(lib, item["id"].toString());
        });
    }
    void launch(QJsonObject playback) {
        if (draftSelected() && !playback.isEmpty() && mWindow->recordingHost())
            mWindow->recordingHost()->recording().rememberOptions(playback);
        accept();
        QTimer::singleShot(0, mWindow, [window = mWindow, playback] {
            auto* host = window->recordingHost();
            if (!host || !window->isActiveWindow() || !host->startRecording(playback))
                window->showLeanNotice(leanText("Check the active window, text input and orientation.",
                                                "请检查窗口焦点、文字输入状态和画面方向"));
        });
    }
    EmulatorQtWindow* mWindow;
    QJsonObject mLibrary, mItem;
    QComboBox *mList = new QComboBox, *mMode = new QComboBox, *mSpeed = new QComboBox;
    QSpinBox *mCount = new QSpinBox, *mDuration = new QSpinBox, *mInterval = new QSpinBox;
    QLineEdit* mName = new QLineEdit;
    QLabel* mInfo = new QLabel;
    QPushButton *mRecord, *mPlay, *mSave, *mDelete;
};
}  // namespace modavd::keymap
