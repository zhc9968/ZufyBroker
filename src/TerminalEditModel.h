#pragma once

#include <algorithm>
#include <cstddef>

namespace zb {

struct TerminalSelectionMap {
    int cursor = 0;
    int anchor = 0;
    bool hasSelection = false;
};

// Remaps the caret and selection when new output is appended to an existing
// terminal transcript. The editable input follows the transcript, so positions
// inside the input move by the appended length while historical output stays
// fixed. The terminal control can then restore selection without locking the
// mouse to the caret.
inline TerminalSelectionMap RemapTerminalSelectionAfterAppend(
    int oldTranscriptLength, int newTranscriptLength, std::size_t inputLength,
    int cursor, int selectionStart, int selectionEnd) {
    const int delta = (std::max)(0, newTranscriptLength - oldTranscriptLength);
    const bool hasSelection = selectionStart != selectionEnd;
    TerminalSelectionMap mapped;
    mapped.hasSelection = hasSelection;

    if (!hasSelection) {
        if (cursor > oldTranscriptLength) {
            mapped.cursor = cursor + delta;
        } else if (cursor == oldTranscriptLength && inputLength == 0) {
            mapped.cursor = cursor + delta;
        } else {
            mapped.cursor = cursor;
        }
        mapped.anchor = mapped.cursor;
        return mapped;
    }

    const int oldStart = (std::min)(selectionStart, selectionEnd);
    const int oldEnd = (std::max)(selectionStart, selectionEnd);
    const int newStart =
        oldStart > oldTranscriptLength ||
                (oldStart == oldTranscriptLength && oldEnd > oldStart)
            ? oldStart + delta
            : oldStart;
    const int newEnd =
        oldEnd > oldTranscriptLength ? oldEnd + delta : oldEnd;

    const bool cursorWasAtEnd = cursor == oldEnd;
    if (cursorWasAtEnd) {
        mapped.anchor = newStart;
        mapped.cursor = newEnd;
    } else {
        mapped.anchor = newEnd;
        mapped.cursor = newStart;
    }
    return mapped;
}

}  // namespace zb
