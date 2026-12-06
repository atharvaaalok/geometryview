#include "annotate/appearance.h"

#include <algorithm>

namespace geo::annotate {

void toneFaces(model::FaceState& state, std::span<const Composed::FaceTone> faces) {
    for (const Composed::FaceTone& face : faces) {
        state.setFaceTone(face.occurrence, face.face, face.tone);
    }
}

bool needsCopy(const model::FaceState& own, const Composed& composed, const Presentation& shown) {
    if (!composed.faceTones.empty()) {
        return true;
    }
    if (!shown.focused || composed.empty()) {
        return false;
    }
    if (shown.context != Context::Quiet) {
        return true;
    }
    if (!shown.reveal) {
        return false;
    }
    const usize count = std::min<usize>(composed.tones.size(), own.occurrenceCount());
    for (u32 o = 0; o < count; ++o) {
        if (composed.tones[o] != 0 && own.anyFace(o, kStateHidden)) {
            return true;
        }
    }
    return false;
}

void present(model::FaceState& state, const Composed& composed, const Presentation& shown) {
    toneFaces(state, composed.faceTones);
    if (!shown.focused || composed.empty()) {
        return;
    }
    const u32 count = u32(std::min<usize>(composed.tones.size(), state.occurrenceCount()));
    if (shown.reveal) {
        // A part named whole shows whole; of a part named by its faces, the part and those faces.
        for (u32 o = 0; o < count; ++o) {
            if (composed.tones[o] != 0 && state.anyFace(o, kStateHidden)) {
                state.clearOccurrence(o, kStateHidden);
            }
        }
        for (const Composed::FaceTone& face : composed.faceTones) {
            if (face.occurrence < count) {
                state.set({face.occurrence, model::Target::kWholeOccurrence}, kStateHidden, false);
                state.set({face.occurrence, face.face}, kStateHidden, false);
            }
        }
    }
    if (shown.context != Context::Quiet) {
        std::vector<u8> named(composed.tones.begin(), composed.tones.begin() + count);
        for (const Composed::FaceTone& face : composed.faceTones) {
            if (face.occurrence < count) {
                named[face.occurrence] = 1;
            }
        }
        state.setAllBut(named, shown.context == Context::Glass ? kStateGhost : kStateHidden);
    }
}

} // namespace geo::annotate
