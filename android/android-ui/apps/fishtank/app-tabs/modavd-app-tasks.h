// Copyright 2026 wess09
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "app-tabs/modavd-app-task-model.h"

#include <QElapsedTimer>
#include <QObject>
#include <QSet>
#include <QTimer>

#include <functional>

class QProcess;

// Owned and called on the Qt UI thread. No ADB wait blocks the window: a click
// is published at once as if Android had already followed it, and taken back
// if it does not.
class ModavdAppTasks final : public QObject {
public:
    explicit ModavdAppTasks(QObject* parent = nullptr);
    ~ModavdAppTasks() override;

    void start(const QString& adbPath, int adbServerPort, const QString& serial);
    void stop();
    void requestRefresh();
    // Do not publish the package suffix / fallback glyph during a first lookup.
    bool waitingForMetadata(const QString& package) const;
    void focus(const QString& token);
    void close(const QString& token);
    // The guest got a Home key.
    void homePressed();

    // |waiting|: Android has yet to bring the app that is shown as focused, or
    // the home screen, to the front.
    std::function<void(const ModavdAppTaskSnapshot&, bool waiting)> onSnapshot;
    // Android did not switch to |task|, or did not close it.
    std::function<void(const ModavdAppTask& task, bool closing)> onFailed;
    // Android did not go to the home screen.
    std::function<void()> onHomeFailed;
    // Asks for another Home key: the last one may have been overtaken by a
    // switch to an app that was already on its way.
    std::function<void()> onHomeAgain;

private:
    enum class Stage { Poll, Act };

    ModavdAppTaskSnapshot shown() const;
    void publish();
    void clicked();
    // Drops what the last snapshot confirms from the clicks.
    void settle();
    // What |snapshot| has in front: a task id, kHome or kNothing.
    static int inFront(const ModavdAppTaskSnapshot& snapshot);
    // Takes |failed| back and says so.
    void fail(const modavd_app_tasks::Clicks& failed);
    void dropRequest();
    // The guest is out of reach: takes the clicks and the tabs back.
    void lose();
    void startWatcher();
    void readWatcher(QProcess* process);
    void endWatcher(QProcess* process);
    void schedule(int delayMs);
    void advance();
    QProcess* createProcess(const QString& script, bool input = false);
    void requestMetadata();
    void completeMetadata(QProcess* process, bool succeeded);
    void readMetadata(QByteArray data, const QStringList& requested, bool priming);
    void resetMetadata();
    void applyMetadata();
    struct Metadata {
        QString label;
        QByteArray icon;
        qint64 refreshAt = 0;
        bool attempted = false;
    };
    void run(Stage stage, const QString& script);
    void complete(QProcess* process, Stage stage, bool succeeded);
    void accept(ModavdAppTaskSnapshot snapshot);
    void invalidate();

    QString mAdb;
    QStringList mArguments;
    QProcess* mRequest = nullptr;
    QProcess* mWatcher = nullptr;
    QProcess* mMetadataRequest = nullptr;
    QElapsedTimer mMetadataClock;
    QHash<QString, Metadata> mMetadata;
    QStringList mPendingPackages;
    QByteArray mMetadataResult;
    QByteArray mOutput;
    QByteArray mWatchBuffer;
    bool mLauncherPrimed = false;
    bool mWatchReady = false;
    bool mRefresh = false;
    QTimer mTick;
    QTimer mWatchRetry;
    int mWatchRetryMs = 1000;
    // Keeps the tabs through a short break of the connection.
    QTimer mGrace;
    int mFailures = 0;
    QTimer mKick;
    quint64 mEpoch = 0;
    ModavdAppTaskSnapshot mSnapshot;

    // What was clicked and Android has not shown yet, the part of it that no
    // request has carried yet, and the part the running one carries.
    modavd_app_tasks::Clicks mClicks;
    modavd_app_tasks::Clicks mUnsent;
    modavd_app_tasks::Clicks mSending;
    Stage mStage = Stage::Poll;
    // By when Android has to have followed.
    QTimer mLimit;
    // That time is up; the next answer decides.
    bool mOverdue = false;
    int mVerifyMs = 0;
    static constexpr int kHome = 0;
    static constexpr int kNothing = -1;
    // What may be in front on the way to the last click: what was there before
    // the first one, and what the clicks in between asked for.
    QSet<int> mOnTheWay;
    bool mHomeAgain = false;
};
