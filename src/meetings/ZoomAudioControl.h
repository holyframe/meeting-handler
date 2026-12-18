#pragma once

#include "ManagedMeeting.h"
#include <QRegularExpression>

namespace zoom_audio {
using Microphone = ManagedMeeting::Microphone;

// Zoom labels the button with the action it offers. Participant names and
// group commands must never be inferred to be the local microphone.
inline Microphone classifyButton(const QString& name) {
    static const QRegularExpression action(
        R"(^(unmute|mute)(?: (?:my |your )?(?:audio|microphone|mic))?(?:\s*\(alt\s*\+\s*a\))?$)");
    const auto text = name.simplified().toLower();
    if (text == "join audio" || text == "connect audio") return Microphone::AudioNotConnected;
    const auto match = action.match(text);
    if (!match.hasMatch()) return Microphone::Unknown;
    return match.captured(1) == "mute" ? Microphone::Unmuted : Microphone::Muted;
}

inline int score(const QString& name, bool toolbar, bool participant) {
    if (participant || classifyButton(name) == Microphone::Unknown) return 0;
    const auto text = name.simplified().toLower();
    const bool local = text.contains(" my ") || text.contains(" your ") || text.contains("alt");
    return (toolbar ? 4 : 0) + (local ? 2 : 1);
}

struct Choice {
    int best = 0;
    int index = -1;
    void consider(int candidate, int strength) {
        if (strength == best) index = -1;
        if (strength > best) {
            best = strength;
            index = candidate;
        }
    }
};
}
