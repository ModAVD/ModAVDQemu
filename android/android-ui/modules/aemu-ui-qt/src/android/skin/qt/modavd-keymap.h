// Copyright 2026 ModAVD contributors. SPDX-License-Identifier: Apache-2.0
#pragma once

#include <QFileSystemWatcher>
#include <QHash>
#include <QJsonObject>
#include <QMap>
#include <QPointF>
#include <QRect>
#include <optional>
#include <array>
#include <QSize>
#include <QSet>
#include <QTimer>
#include <functional>

#include "modavd-native-contacts.h"
#include "modavd-recording.h"

std::optional<int> modavdKeymapSequenceRemainingMs(const QJsonObject& action);
QString modavdKeymapCodeForScan(int scan);
// Windows may mark the other physical switch for a shared VK as a repeat.
inline int modavdKeymapPairedScan(int scan) {
    const int base = scan & ~0x100;
    return base == 0x1c || (base >= 0x47 && base <= 0x53 &&
           base != 0x4a && base != 0x4c && base != 0x4e) ? scan ^ 0x100 : 0;
}
QString modavdExtendedKeyLabel(const QString& code);
bool modavdExtendedKey(const QString& code);
bool modavdWheelKey(const QString& code);
inline int modavdWheelDelta(QPoint angle, Qt::KeyboardModifiers modifiers) {
#ifdef _WIN32
    // Qt on Windows puts Alt + vertical wheel on the horizontal axis.
    if (!angle.y() && modifiers.testFlag(Qt::AltModifier)) return angle.x();
#else
    Q_UNUSED(modifiers);
#endif
    return angle.y();
}
bool modavdReservedKey(const QString& code, bool control, bool alt, bool shift);
std::optional<QPointF> modavdKeymapCursorTarget(QRect display, QPoint cursor, QPointF from);
bool modavdKeymapGuestKeyTrigger(const QJsonObject& trigger);
int modavdKeymapGuestKeyCode(const QString& key);
QSet<int> modavdKeymapGuestKeys(const QJsonObject& capabilities, const QString& operation);
bool modavdKeymapViewportMatches(const QJsonObject& viewport, QSize size,
                                 int rotation);

class ModavdKeymap final {
public:
    using Touch = ModavdNativeContacts::Touch;
    enum Modifier { Shift = 1, Control = 2, Alt = 4 };
    struct Output {
        std::function<void(Touch, int, QPointF)> touch;
        std::function<void(int, bool)> key;
        std::function<void()> changed;
        std::function<void(int, QPointF)> nativeUp;
        std::function<void()> nativePenUp;
        std::function<void(int, bool)> guestKey;
        // Only paired Next windows load through the validating manager callback.
        std::function<void(QObject*, quint32, std::function<void(QJsonObject)>)> snapshot;
        // Mouse buttons supply the event position. Keyboard presses sample on demand.
        std::function<std::optional<QPointF>(QPointF, std::optional<QPoint>)> cursorTarget;
    };

    using Clock = qint64 (*)();  // monotonic milliseconds
    ModavdKeymap(QString path, Output output, Clock clock = nullptr);
    static bool validMacro(const QJsonObject& macro);
    bool reload();
    bool reloadSaved(const QJsonObject& saved);
    QJsonObject runtime() const;
    void viewportChanged(QSize size, int rotation);
    void setCapabilities(const QJsonObject& capabilities);
    void setEditing(bool editing);
    void setPaused(bool paused);
    ModavdRecording& recording() { return mRecording; }
    bool startRecording(const QJsonObject& playback = {});
    bool showEmergencyStop() const {
        return mOutput.snapshot && (mRecording.active() || mEmergencyStopped || mDocument["enabled"].toBool());
    }
    bool looping() const { return mLooping; }
    bool emergencyStopped() const { return mEmergencyStopped; }
    void setEmergencyStopped(bool stopped);
    void setTextMode(bool textMode);
    void prepareNativeInput();
    std::optional<int> nativeTouch(quintptr device, int id, Touch phase, QPointF position);
    bool nativePen(Touch phase, bool inContact);
    void cancelNativeTouches(std::optional<quintptr> device = {});
    void inputLost(bool keepRecording = false);
    void screenLeft();
    Qt::MouseButtons nativeButtons(Qt::MouseButtons buttons) const;
    void guestState(bool running, bool reset);
    void setGuestKeyReplayWindow(int ms) { mGuestKeyReplayMs = ms; }
    void cancel();
    bool editing() const { return mEditing; }
    bool compatible() const;
    bool hintsVisible() const { return ready() && !mTextMode && mDocument["showHints"].toBool(); }
    const QJsonObject& document() const { return mDocument; }
    QString status(bool chinese) const;

    bool wheelInput(int delta, int mods, QPoint position);

    // id identifies the physical switch, including left/right modifiers.
    // Mouse ids are negative. Only a new press in the content area can bind.
    bool input(int id, const QString& code, int mods, bool down, bool repeat,
               bool inContent, bool reserved, bool otherHeld = false,
               std::optional<QPoint> mousePosition = {});

private:
    enum class Action { Tap, Hold, Aim, Sequence, Macro, Swipe, Joystick, LdPlayerJoystick, Back, Home, GuestKeyHold, GuestKeyPulse };
    struct Step {
        std::optional<QPointF> point;  // empty for a wait
        int duration;
    };
    struct SequenceRun {
        int nextStep = 0;
        qint64 due = 0;
    };
    struct MacroFrame {
        int navigation = 0;
        int at = 0;
        QVector<std::pair<int, QPointF>> moves, downs;
        QVector<int> ups;
    };
    using MacroPhase = QVector<MacroFrame>;
    struct MacroPlan {
        MacroPhase press, release;
        bool holdLoop = false, toggleLoop = false, restart = false, navigation = false;
        int interval = 0, count = 0, duration = 0;
        bool needsControls() const { return interval || restart || navigation; }
    };
    struct MacroRun {
        int frame = 0;
        qint64 start = 0, due = 0;
        quint64 order = 0;
        bool releasing = false;
        int completed = 0;
        qint64 deadline = 0;
        const MacroPhase& phase(const MacroPlan& plan) const {
            return releasing ? plan.release : plan.press;
        }
    };
    struct Rule {
        QString code;
        QStringList directions;  // up, down, left, right
        int mods = 0;
        int modifier = 0;
        int guestKey = 0;
        bool immediate = false;
        Action action = Action::Tap;
        QVector<Step> steps;
        MacroPlan macro;
        QPointF from, to;
        bool toCursor = false;
        double radius = 0;
        int duration = 0;
    };
    enum class Owner { Native, Action, Modifier, Wait };
    struct Press {
        Owner owner = Owner::Native;
        int rule = -1;
        int modifier = 0;
        int direction = -1;
        quint64 order = 0;
        bool guestDown = false;
        bool isolated = false;
    };
    struct WheelMotion {
        enum class Phase { Opening, Turning, Settled };
        Phase phase = Phase::Opening;
        QPointF heading, requested, turnFrom;  // offsets from the center
        int frame = 0, settleFrame = 0;
        bool pendingDown = true;
        qint64 due = 0, settleDue = 0;
    };
    struct Contact {
        int id;
        QPointF position;
        qint64 start;
        std::optional<WheelMotion> wheel;
        QPointF swipeEnd;
    };

    void requestSnapshot(bool retryHandshake = true);
    bool readDocument(bool retryOnReadError, const QJsonObject* saved = nullptr);
    bool applyDocument(const QJsonObject& doc);
    bool parseRules(const QJsonObject& profile, const QJsonArray& macros, QVector<Rule>* rules) const;
    static bool compileMacro(const QJsonObject& macro, MacroPlan* plan);
    static bool compilePhase(const QJsonArray& steps, bool allowHeld, MacroPhase* plan);
    bool supportsCurrentActions() const;
    bool roomFor(int count) const;
    void stopMacro(int rule);
    void cancelExcept(int rule);
    void updateLoopState();
    void advanceMacros(qint64 now, int* next);
    bool ready() const;
    int match(const QString& code, int mods, int* direction) const;
    void start(int rule, quint64 order = 0, std::optional<QPoint> mousePosition = {});
    bool beginContact(int rule, QPointF position, qint64 now);
    void advanceSequence(int rule, qint64 now);
    void end(int rule);
    void releaseGuestKey(int key);
    void move(int rule, QPointF position);
    void updateJoystick(int rule);
    void aim(int rule);
    void advanceWheel(int rule, qint64 now);
    void tick();
    bool release(int id, bool complete);
    void setError(const QString& error);

    QString mPath;
    Output mOutput;
    QFileSystemWatcher mWatcher;
    QTimer mReadRetry;
    QTimer mTimer;
    Clock mNow;
    ModavdRecording mRecording;
    qint64 mNextTick = 0;
    QJsonObject mDocument, mProfile;
    QVector<Rule> mRules;
    QHash<int, Press> mPresses;
    ModavdNativeContacts mNative;
    QVector<std::pair<int, QPointF>> mPendingNativeUps;
    bool mPendingPenUp = false;
    QHash<int, Contact> mContacts;
    QMap<int, SequenceRun> mSequences;  // binding order breaks ties for touch slots
    QMap<int, MacroRun> mMacros;
    bool mSupportsMacros = false;
    bool mSupportsRelease = false;
    bool mNeedsRelease = false;
    bool mSupportsControls = false, mNeedsControls = false;
    bool mLooping = false;
    bool mSupportsCursor = false, mNeedsCursor = false;
    bool mSupportsWheelAim = false, mNeedsWheelAim = false;
    int mScrollRule = -1, mScrollRemainder = 0;
    QHash<int, int> mScrollTaps;
    bool mSupportsExtendedKeys = false, mNeedsExtendedKeys = false;
    QHash<int, qint64> mEarliestWheelDown;
    QVector<Contact> mPendingTouchUps;
    QVector<int> mPendingKeyUps;
    QSet<int> mRequiredGuestKeys, mAvailableGuestKeys;
    QHash<int, QSet<int>> mGuestKeyHolds;  // guest key -> active rules
    QVector<int> mPendingGuestKeyUps;
    QHash<int, qint64> mRecentGuestKeyUps;
    int mGuestKeyReplayMs = 0;
    QSize mSize;
    int mRotation = 0;
    int mDeferredModifiers = 0;
    quint64 mOrder = 0;
    bool mEditing = false, mPaused = false, mTextMode = false;
    bool mEmergencyStopped = false;
    bool mGuestRunning = true;
    quint32 mGuestEpoch = 1;
    quint64 mRequested = 0;
    bool mLoading = false, mInFlight = false, mVerified = false;
    QString mError;
};
