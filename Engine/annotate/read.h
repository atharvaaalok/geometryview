// Reading what layers (Docs/api/annotations-1.md) and api/2's drawings and appearances
// (Docs/api/protocol-2.md) share, from JSON: ids, tones, points and targets. Each reader reads one
// value whatever it is, so the document stays in step, and returns whether it was what was asked
// for.
#pragma once

#include "annotate/address.h"
#include "annotate/drawing.h"
#include "base/json.h"
#include "base/types.h"

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace geo::annotate {

inline constexpr u32 kMaxPath = 256;
inline constexpr u32 kMaxFaces = 4096;
/// The farthest a coordinate or a radius may be, in millimetres: a thousand kilometres. Further, a
/// point is a mistake, and as a float on the GPU, past about 3e38, it is no point at all.
inline constexpr double kMaxCoordinate = 1e9;

/// Characters, as the schemas count them: code points, so a byte that continues one is not counted.
usize characters(std::string_view text);
/// An id as layers and drawings give them: 1 to 64 letters, digits and . _ : -, from a letter or
/// digit.
bool validId(std::string_view id);
/// "#123" as 123: a # and at most ten digits, not starting with 0, that fit in 32 bits.
std::optional<u32> sourceId(std::string_view text);
/// "#rrggbb" or "#rrggbbaa" as RGBA8, red in the low byte; opaque without alpha.
std::optional<u32> colorNamed(std::string_view text);
std::optional<Tone> toneNamed(std::string_view name);

bool text(json::Reader& r, std::string& out);
bool finite(json::Reader& r, double& out);
/// Three numbers, each within kMaxCoordinate.
bool point(json::Reader& r, Point& out);
bool nonZero(const Point& p);
/// 1 to `most` ids like "#12".
bool sourceIds(json::Reader& r, std::vector<u32>& out, u32 most);
/// 1 to kMaxPath names, each a name or [name, instance].
bool nameSteps(json::Reader& r, std::vector<NameStep>& out);
/// A target: exactly one of occurrence, names and part, and optionally faces; else false, with why
/// it is skipped, as "its target ...". With `document`, a `document` member is read into it: the
/// open file's place, from 0, as api/2 names nodes beside several files.
bool target(json::Reader& r, Target& out, std::string& why, u32* document = nullptr);

} // namespace geo::annotate
