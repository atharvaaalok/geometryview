// What programs that drive the viewer declare for the person to use: commands and panels
// (annotate/programs.h). Nothing here draws a frame: the Programs view is chrome, painted by the
// front ends from the display list published here.

#include "base/fmt.h"
#include "base/json.h"
#include "core/core.h"

#include <algorithm>

namespace geo::engine {

void Core::setPrograms(std::string_view declared) {
    std::vector<annotate::Program> read;
    std::string error;
    if (!annotate::readPrograms(declared, read, error)) {
        std::string report = "{\"error\": ";
        json::writeString(report, error);
        report += "}";
        emit(GeoEventPrograms, report.c_str());
        return;
    }
    programs_ = std::move(read);
    annotate::grantKeys(programs_, takenKeys_);
    emit(GeoEventPrograms, annotate::programsReport(programs_).c_str());
    publishPrograms();
}

void Core::setTakenKeys(std::string_view keys) {
    takenKeys_.clear();
    while (!keys.empty()) {
        const usize end = std::min(keys.find(' '), keys.size());
        if (const std::optional<std::string> key = annotate::normalKey(keys.substr(0, end))) {
            takenKeys_.push_back(*key);
        }
        keys.remove_prefix(std::min(end + 1, keys.size()));
    }
    if (!programs_.empty()) {
        annotate::grantKeys(programs_, takenKeys_);
        emit(GeoEventPrograms, annotate::programsReport(programs_).c_str());
        publishPrograms();
    }
}

void Core::setProgramsWidth(float width) {
    programsWidth_ = std::max(0.0f, width);
    publishedPrograms_.clear();
    publishPrograms();
}

void Core::useProgram(u32 target) {
    // A control of a card a program answered (core_hooks.cpp): its program is told.
    if ((target >> 24) >= annotate::kCardPrograms) {
        if (const std::optional<std::string> use =
                annotate::usePrograms(cardProgram_, target - (annotate::kCardPrograms << 24))) {
            emit(GeoEventProgramCommand, use->c_str());
            publishDetail();
        }
        return;
    }
    if (const std::optional<std::string> use = annotate::usePrograms(programs_, target)) {
        emit(GeoEventProgramCommand, use->c_str());
        publishPrograms(); // a toggle flipped, or a choice taken
    }
}

bool Core::programKey(std::string_view key) {
    const std::optional<std::string> use = annotate::programKey(programs_, key);
    if (use) {
        emit(GeoEventProgramCommand, use->c_str());
    } else if ((reports_ & GeoReportKeys) != 0 && !key.empty() && key.size() <= 16) {
        // Nothing took it: said to programs that hear keys, as commands name keys ("shift+k").
        const bool shift = key.starts_with("shift+");
        std::string said = "{\"key\": ";
        json::writeString(said, shift ? key.substr(6) : key);
        said += shift ? R"(, "modifiers": ["shift"]})" : R"(, "modifiers": []})";
        emit(GeoEventKey, said.c_str());
    }
    return use.has_value();
}

// Lays the Programs view out again and publishes it if it changed, or that it is empty.
void Core::publishPrograms() {
    if (programsWidth_ <= 0.0f) {
        return;
    }
    programsDisplay_.clear();
    const float height = annotate::layoutPrograms(programs_, programsWidth_, programsDisplay_);
    const bool shown = !programsDisplay_.items().empty();
    std::string bytes;
    if (shown) {
        const std::vector<GeoGalleryItem>& items = programsDisplay_.items();
        bytes.assign(reinterpret_cast<const char*>(items.data()),
                     items.size() * sizeof(GeoGalleryItem));
        bytes += programsDisplay_.textBuffer();
        bytes += fmt("{}", height);
    }
    if (bytes == publishedPrograms_ && !publishedPrograms_.empty()) {
        return;
    }
    const bool wasShown = !publishedPrograms_.empty();
    publishedPrograms_ = std::move(bytes);
    if (!shown && !wasShown) {
        return;
    }
    host_.publishPrograms(shown ? &programsDisplay_ : nullptr, height);
    emit(GeoEventProgramsChanged);
}

} // namespace geo::engine
