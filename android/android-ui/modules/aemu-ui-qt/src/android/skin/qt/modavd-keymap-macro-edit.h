// Copyright 2026 Ji Mao Cai
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QPointF>
#include <QSet>
#include <QUuid>
#include <algorithm>

namespace modavd::keymap {

inline QJsonValue macroAnchor(const QJsonObject& macro) {
    for (const auto entry : macro.value("onPress").toArray()) {
        const auto step = entry.toObject();
        const auto point = step.value(step.value("op") == "swipe" ? "from" : "point");
        if (point.isArray()) return point;
    }
    return {};
}

// Apply one translation to the entire gesture. Clamping points separately
// could flatten a swipe or change the distance between two fingers.
inline QPointF boundedMacroOffset(const QJsonObject& macro, QPointF offset) {
    for (const char* phase : {"onPress", "onRelease"}) {
        for (const auto entry : macro.value(phase).toArray()) {
            const auto step = entry.toObject();
            for (const char* field : {"point", "from", "to"}) {
                const auto p = step.value(field).toArray();
                if (p.size() != 2) continue;
                const double x = p[0].toDouble(), y = p[1].toDouble();
                offset.setX(std::clamp(offset.x(), -x, 1.0 - x));
                offset.setY(std::clamp(offset.y(), -y, 1.0 - y));
            }
        }
    }
    return offset;
}

inline void transformMacro(QJsonObject& macro, const QJsonObject& viewport, QPointF offset) {
    macro.insert("viewport", viewport);
    // Points are normalized to the displayed image, which stays upright when
    // the guest turns. Like ordinary controls, macros keep their positions
    // when adapted. Only a drag moves them.
    if (offset.isNull()) return;
    for (const char* phase : {"onPress", "onRelease"}) {
        if (!macro.contains(phase)) continue;
        auto steps = macro.value(phase).toArray();
        for (auto entry : steps) {
            auto step = entry.toObject();
            for (const char* field : {"point", "from", "to"}) {
                const auto p = step.value(field).toArray();
                if (p.size() != 2) continue;
                step.insert(field, QJsonArray{p[0].toDouble() + offset.x(),
                                              p[1].toDouble() + offset.y()});
            }
            entry = step;
        }
        macro.insert(phase, steps);
    }
}

inline QString macroCopyName(const QString& name, const QJsonArray& macros) {
    QSet<QString> names;
    for (const auto value : macros)
        names.insert(value.toObject().value("name").toString().toCaseFolded());
    for (int n = 2; ; ++n) {
        const auto suffix = QStringLiteral(" (%1)").arg(n);
        auto stem = name.left(128 - suffix.size());
        if (!stem.isEmpty() && stem.back().isHighSurrogate()) stem.chop(1);
        const auto candidate = stem + suffix;
        if (!names.contains(candidate.toCaseFolded())) return candidate;
    }
}

enum class MacroEdit { Ok, Missing, Full };

// Adapt a whole profile, or drag a single binding. Only split definitions
// used outside that edit. A second edit then reuses the private definition.
inline MacroEdit editMacros(QJsonObject& document, QJsonObject& profile,
                            const QJsonObject& viewport, qsizetype dragged = -1,
                            QPointF offset = {}) {
    auto macros = document.value("macros").toArray();
    auto bindings = profile.value("bindings").toArray();
    QSet<QString> shared;
    const auto protect = [&](const QJsonObject& other) {
        for (const auto entry : other.value("bindings").toArray())
            shared.insert(entry.toObject().value("action").toObject().value("macroId").toString());
    };
    for (const auto value : document.value("profiles").toArray()) {
        const auto other = value.toObject();
        if (other.value("id") != profile.value("id")) protect(other);
    }
    protect(document.value("replacementBackup").toObject().value("profile").toObject());
    if (dragged >= 0) {
        for (qsizetype i = 0; i < bindings.size(); ++i)
            if (i != dragged)
                shared.insert(bindings.at(i).toObject().value("action").toObject().value("macroId").toString());
    }

    QHash<QString, QString> edited;
    for (qsizetype i = 0; i < bindings.size(); ++i) {
        if (dragged >= 0 && i != dragged) continue;
        auto binding = bindings.at(i).toObject();
        auto action = binding.value("action").toObject();
        if (action.value("type") != "macroRef") continue;
        const auto id = action.value("macroId").toString();
        if (!edited.contains(id)) {
            qsizetype index = 0;
            while (index < macros.size() && macros.at(index).toObject().value("id") != id)
                ++index;
            if (id.isEmpty() || index == macros.size()) return MacroEdit::Missing;
            auto macro = macros.at(index).toObject();
            transformMacro(macro, viewport, offset);
            if (shared.contains(id)) {
                if (macros.size() >= 128) return MacroEdit::Full;
                macro.insert("id", QUuid::createUuid().toString(QUuid::WithoutBraces));
                macro.insert("name", macroCopyName(macro.value("name").toString(), macros));
                macros.append(macro);
            } else {
                macros.replace(index, macro);
            }
            edited.insert(id, macro.value("id").toString());
        }
        action.insert("macroId", edited.value(id));
        binding.insert("action", action);
        bindings.replace(i, binding);
    }
    if (!edited.isEmpty()) {
        document.insert("macros", macros);
        profile.insert("bindings", bindings);
    }
    profile.insert("viewport", viewport);
    return MacroEdit::Ok;
}

}  // namespace modavd::keymap
