#include "annotate/read.h"

#include "base/fmt.h"

#include <algorithm>
#include <cmath>

namespace geo::annotate {
namespace {

using Kind = json::Reader::Kind;

// A step's name: empty names a node that has none, as an STL's only node.
bool nameText(const std::string& name) {
    return characters(name) <= 1024;
}

} // namespace

// Characters, as the schema counts them: code points, so a byte that continues one is not counted.
usize characters(std::string_view text) {
    return usize(
        std::count_if(text.begin(), text.end(), [](char c) { return (u8(c) & 0xC0) != 0x80; }));
}

bool validId(std::string_view id) {
    const auto plain = [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
    };
    return !id.empty() && id.size() <= 64 && plain(id[0]) &&
           std::all_of(id.begin(), id.end(), [&](char c) {
               return plain(c) || c == '.' || c == '_' || c == ':' || c == '-';
           });
}

std::optional<u32> colorNamed(std::string_view text) {
    if ((text.size() != 7 && text.size() != 9) || text[0] != '#') {
        return std::nullopt;
    }
    const auto digit = [](char c) -> int {
        return c >= '0' && c <= '9'   ? c - '0'
               : c >= 'a' && c <= 'f' ? c - 'a' + 10
               : c >= 'A' && c <= 'F' ? c - 'A' + 10
                                      : -1;
    };
    u32 bytes[4] = {0, 0, 0, 255};
    for (usize k = 0; k + 1 < text.size(); k += 2) {
        const int hi = digit(text[k + 1]), lo = digit(text[k + 2]);
        if (hi < 0 || lo < 0) {
            return std::nullopt;
        }
        bytes[k / 2] = u32(hi * 16 + lo);
    }
    return bytes[0] | (bytes[1] << 8) | (bytes[2] << 16) | (bytes[3] << 24);
}

// "#123" as 123: a # and at most ten digits, not starting with 0, that fit in 32 bits.
std::optional<u32> sourceId(std::string_view text) {
    if (text.size() < 2 || text.size() > 11 || text[0] != '#' || text[1] == '0') {
        return std::nullopt;
    }
    u64 value = 0;
    for (const char c : text.substr(1)) {
        if (c < '0' || c > '9') {
            return std::nullopt;
        }
        value = value * 10 + u64(c - '0');
    }
    return value <= 0xFFFFFFFFu ? std::optional<u32>(u32(value)) : std::nullopt;
}

std::optional<Tone> toneNamed(std::string_view name) {
    for (u32 t = 0; t < kToneCount; ++t) {
        if (name == toneName(Tone(t))) {
            return Tone(t);
        }
    }
    return std::nullopt;
}

bool text(json::Reader& r, std::string& out) {
    if (r.peek() == Kind::String) {
        return r.string(out);
    }
    r.skip();
    return false;
}

bool finite(json::Reader& r, double& out) {
    if (r.peek() == Kind::Number) {
        return r.number(out) && std::isfinite(out);
    }
    r.skip();
    return false;
}

bool point(json::Reader& r, Point& out) {
    if (r.peek() != Kind::Array) {
        r.skip();
        return false;
    }
    r.beginArray();
    u32 count = 0;
    bool ok = true;
    while (r.nextItem()) {
        double value = 0.0;
        const bool read = finite(r, value) && std::abs(value) <= kMaxCoordinate;
        if (read && count < 3) {
            out[count] = value;
        } else {
            ok = false;
        }
        ++count;
    }
    return ok && count == 3;
}

bool nonZero(const Point& p) {
    return p[0] != 0.0 || p[1] != 0.0 || p[2] != 0.0;
}

bool sourceIds(json::Reader& r, std::vector<u32>& out, u32 most) {
    if (r.peek() != Kind::Array) {
        r.skip();
        return false;
    }
    r.beginArray();
    bool ok = true;
    std::string id;
    while (r.nextItem()) {
        const bool read = text(r, id);
        const std::optional<u32> value = read ? sourceId(id) : std::nullopt;
        if (value && out.size() < most) {
            out.push_back(*value);
        } else {
            ok = false;
        }
    }
    return ok && !out.empty();
}

bool nameSteps(json::Reader& r, std::vector<NameStep>& out) {
    if (r.peek() != Kind::Array) {
        r.skip();
        return false;
    }
    r.beginArray();
    bool ok = true;
    while (r.nextItem()) {
        NameStep step;
        if (r.peek() == Kind::String) {
            ok &= r.string(step.name) && nameText(step.name);
        } else if (r.peek() == Kind::Array) {
            // [name, instance]
            r.beginArray();
            u32 count = 0;
            while (r.nextItem()) {
                double instance = -1.0;
                if (count == 0) {
                    ok &= text(r, step.name) && nameText(step.name);
                } else if (count == 1 && finite(r, instance) && instance >= 0.0 &&
                           instance == std::floor(instance) && instance < 4294967295.0) {
                    step.instance = u32(instance);
                } else {
                    if (count > 1) {
                        r.skip();
                    }
                    ok = false;
                }
                ++count;
            }
            ok &= count == 2;
        } else {
            r.skip();
            ok = false;
        }
        if (out.size() < kMaxPath) {
            out.push_back(std::move(step));
        } else {
            ok = false;
        }
    }
    return ok; // none names the root
}

bool target(json::Reader& r, Target& out, std::string& why, u32* document) {
    if (r.peek() != Kind::Object) {
        r.skip();
        why = "its target is not an object";
        return false;
    }
    r.beginObject();
    u32 forms = 0;
    bool ok = true;
    std::string unknown, name;
    while (r.nextMember(name)) {
        if (name == "occurrence") {
            ++forms;
            out.form = Target::Form::Occurrence;
            if (!sourceIds(r, out.path, kMaxPath)) {
                ok = false;
                why = "its occurrence is not 1 to 256 ids like \"#12\"";
            }
        } else if (name == "names") {
            ++forms;
            out.form = Target::Form::Names;
            if (!nameSteps(r, out.names)) {
                ok = false;
                why = "its names are not up to 256 names, or [name, number]";
            }
        } else if (name == "part") {
            ++forms;
            out.form = Target::Form::Part;
            std::string id;
            const bool read = text(r, id);
            const std::optional<u32> value = read ? sourceId(id) : std::nullopt;
            if (value) {
                out.part = *value;
            } else {
                ok = false;
                why = "its part is not an id like \"#55\"";
            }
        } else if (name == "document" && document != nullptr) {
            double value = -1.0;
            if (finite(r, value) && value >= 0.0 && value <= 1e6 && value == std::floor(value)) {
                *document = u32(value);
            } else {
                ok = false;
                why = "its document is not a whole number, from 0";
            }
        } else if (name == "faces") {
            if (!sourceIds(r, out.faces, kMaxFaces)) {
                ok = false;
                why = "its faces are not 1 to 4,096 ids like \"#8812\"";
            }
        } else {
            unknown = unknown.empty() ? name : unknown;
            r.skip();
        }
    }
    if (forms != 1) {
        why = forms > 1 ? "its target names more than one of occurrence, names and part"
              : unknown.empty()
                  ? "its target names none of occurrence, names and part"
                  : fmt("its target's form, {}, is not one this viewer knows", unknown);
        return false;
    }
    return ok;
}

} // namespace geo::annotate
