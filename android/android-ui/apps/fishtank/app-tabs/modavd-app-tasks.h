// Copyright 2026 wess09
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "app-tabs/modavd-app-task-model.h"

#include <QElapsedTimer>
#include <QObject>
#include <QTimer>

#include <functional>

class QProcess;

// Owned and called on the Qt UI thread. No ADB wait blocks the window.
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

    std::function<void(const ModavdAppTaskSnapshot&)> onSnapshot;
    std::function<void()> onActionNotConfirmed;

private:
    enum class Stage { Poll, Preflight, Dispatch, Verify };
    struct Action {
        ModavdAppTask task;
        QString boot;
        bool remove;
        int attempts = 0;
    };

    void beginAction(const QString& token, bool remove);
    void finishAction(bool confirmed);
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
    QTimer mKick;
    quint64 mEpoch = 0;
    ModavdAppTaskSnapshot mSnapshot;
    std::optional<Action> mAction;
    Stage mNext = Stage::Poll;
};
