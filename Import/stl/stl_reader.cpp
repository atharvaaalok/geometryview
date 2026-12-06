#include "stl/stl_reader.h"

#include "base/fmt.h"
#include "base/parallel.h"

#include <array>
#include <bit>
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <string_view>

namespace geo::import {
namespace {

constexpr usize kBinaryHeaderSize = 84;
constexpr usize kBinaryRecordSize = 50;
constexpr usize kNormalSize = 12;
constexpr usize kCornersSize = 36;
constexpr usize kFloatsPerTriangle = 9;
constexpr usize kParallelGrainBytes = 1 << 22;

bool isSpace(char c) {
    return c == ' ' || c == '\t' || c == '\r' || c == '\f' || c == '\v';
}

bool isDigit(char c) {
    return c >= '0' && c <= '9';
}

const char* skipSpaces(const char* p, const char* end) {
    while (p < end && isSpace(*p)) {
        ++p;
    }
    return p;
}

// Slow path for numbers the fast path cannot round exactly, correctly rounded and independent of
// the locale. A leading plus, which from_chars does not take, is skipped.
float parseSlow(const char* first, const char* last) {
    if (first < last && *first == '+') {
        ++first;
    }
    float value = 0;
    std::from_chars(first, last, value);
    return value;
}

// Parses a decimal float. When the mantissa fits in 2^53 and the exponent is within 10^22, one
// double operation gives the correctly rounded result, which covers nearly all STL files.
const char* parseFloat(const char* p, const char* end, float& value) {
    static constexpr std::array<double, 23> kPowersOfTen = {
        1e0,  1e1,  1e2,  1e3,  1e4,  1e5,  1e6,  1e7,  1e8,  1e9,  1e10, 1e11,
        1e12, 1e13, 1e14, 1e15, 1e16, 1e17, 1e18, 1e19, 1e20, 1e21, 1e22};
    constexpr u64 kMaxExactMantissa = u64(1) << 53;

    const char* start = p;
    bool negative = false;
    if (p < end && (*p == '-' || *p == '+')) {
        negative = *p == '-';
        ++p;
    }

    u64 mantissa = 0;
    int digits = 0;
    int exponent = 0;
    const char* firstDigit = p;
    while (p < end && isDigit(*p)) {
        if (digits < 18) {
            mantissa = mantissa * 10 + u64(*p - '0');
            digits += mantissa != 0;
        } else {
            ++exponent;
        }
        ++p;
    }
    bool sawDigit = p != firstDigit;
    if (p < end && *p == '.') {
        ++p;
        const char* fraction = p;
        while (p < end && isDigit(*p)) {
            if (digits < 18) {
                mantissa = mantissa * 10 + u64(*p - '0');
                digits += mantissa != 0;
                --exponent;
            }
            ++p;
        }
        sawDigit = sawDigit || p != fraction;
    }
    if (!sawDigit) {
        // Covers "nan" and "inf", which the caller drops as non-finite.
        while (p < end && !isSpace(*p) && *p != '\n') {
            ++p;
        }
        value = p == start ? 0.0f : parseSlow(start, p);
        return p == start ? nullptr : p;
    }
    if (p < end && (*p == 'e' || *p == 'E')) {
        const char* marker = p + 1;
        bool negativeExponent = false;
        if (marker < end && (*marker == '-' || *marker == '+')) {
            negativeExponent = *marker == '-';
            ++marker;
        }
        if (marker < end && isDigit(*marker)) {
            int written = 0;
            while (marker < end && isDigit(*marker)) {
                written = std::min(written * 10 + (*marker - '0'), 100000);
                ++marker;
            }
            exponent += negativeExponent ? -written : written;
            p = marker;
        }
    }

    if (mantissa <= kMaxExactMantissa && exponent >= -22 && exponent <= 22) {
        double result = double(mantissa);
        result = exponent < 0 ? result / kPowersOfTen[usize(-exponent)]
                              : result * kPowersOfTen[usize(exponent)];
        value = float(negative ? -result : result);
    } else {
        value = parseSlow(start, p);
    }
    return p;
}

// The first word of the line at `p`, which starts after any spaces.
std::string_view firstWord(const char* p, const char* lineEnd) {
    const char* end = p;
    while (end < lineEnd && !isSpace(*end)) {
        ++end;
    }
    return {p, usize(end - p)};
}

// The triangles of an ASCII file's part, with each one's facet number among the part's facets.
struct AsciiPart {
    std::vector<float> corners;
    std::vector<u32> numbers;
    u32 facets = 0;
    u32 dropped = 0; // facets that were not three good vertices
};

// Reads the facets of whole lines in [first, last), which begins at a facet. A facet of other than
// three readable vertices is dropped, but keeps its number, so the ones after it keep theirs. Other
// lines are skipped, which tolerates the non-standard `color` lines some exporters write.
void parseAsciiFacets(const char* first, const char* last, AsciiPart& out) {
    std::array<float, 9> facet{};
    u32 vertices = 0;
    bool open = false, valid = false;
    const auto close = [&] {
        if (!open) {
            return;
        }
        if (valid && vertices == 3) {
            out.corners.insert(out.corners.end(), facet.begin(), facet.end());
            out.numbers.push_back(out.facets - 1);
        } else {
            ++out.dropped;
        }
        open = false;
    };
    const char* p = first;
    while (p < last) {
        p = skipSpaces(p, last);
        const char* lineEnd = static_cast<const char*>(std::memchr(p, '\n', usize(last - p)));
        lineEnd = lineEnd ? lineEnd : last;
        const std::string_view word = firstWord(p, lineEnd);
        if (word == "vertex") {
            std::array<float, 3> xyz{};
            const char* cursor = p + word.size();
            bool read = true;
            for (float& coordinate : xyz) {
                cursor = skipSpaces(cursor, lineEnd);
                cursor = parseFloat(cursor, lineEnd, coordinate);
                if (cursor == nullptr) {
                    read = false;
                    break;
                }
            }
            if (open && read && vertices < 3) {
                std::copy(xyz.begin(), xyz.end(), facet.begin() + vertices * 3);
                ++vertices;
            } else {
                valid = false;
            }
        } else if (word == "facet") {
            close();
            open = true;
            valid = true;
            vertices = 0;
            ++out.facets;
        } else if (word == "endfacet") {
            close();
        }
        p = lineEnd + 1;
    }
    close();
}

// Moves `p` forward to the start of the next line whose first word is `facet`, so a parallel range
// starts on a whole facet.
const char* nextFacet(const char* p, const char* end) {
    while (p < end) {
        const char* start = skipSpaces(p, end);
        const char* lineEnd =
            static_cast<const char*>(std::memchr(start, '\n', usize(end - start)));
        lineEnd = lineEnd ? lineEnd : end;
        if (firstWord(start, lineEnd) == "facet") {
            return p;
        }
        p = lineEnd < end ? lineEnd + 1 : end;
    }
    return end;
}

// Appends the vertices of whole lines in [first, last), three to a triangle, for a file of vertex
// lines without facets, which some exporters write.
void parseAsciiVertices(const char* first, const char* last, std::vector<float>& out) {
    static constexpr std::string_view kVertex = "vertex";
    const char* p = first;
    while (p < last) {
        p = skipSpaces(p, last);
        const char* lineEnd = static_cast<const char*>(std::memchr(p, '\n', usize(last - p)));
        lineEnd = lineEnd ? lineEnd : last;
        const usize length = usize(lineEnd - p);
        if (length > kVertex.size() && std::memcmp(p, kVertex.data(), kVertex.size()) == 0 &&
            isSpace(p[kVertex.size()])) {
            std::array<float, 3> xyz{};
            const char* cursor = p + kVertex.size();
            bool valid = true;
            for (float& coordinate : xyz) {
                cursor = skipSpaces(cursor, lineEnd);
                cursor = parseFloat(cursor, lineEnd, coordinate);
                if (cursor == nullptr) {
                    valid = false;
                    break;
                }
            }
            if (valid) {
                out.insert(out.end(), xyz.begin(), xyz.end());
            }
        }
        p = lineEnd + 1;
    }
}

// Moves `p` forward to just past the next newline, so a parallel range starts on a whole line.
const char* nextLine(const char* p, const char* end) {
    const char* newline = static_cast<const char*>(std::memchr(p, '\n', usize(end - p)));
    return newline ? newline + 1 : end;
}

// Reads an ASCII file's triangles in parallel ranges, each starting on a facet, numbered by facet.
// A file of bare vertex lines, with no facets, is read three vertices to a triangle.
void parseAscii(std::span<const u8> file, TriangleSoup& soup) {
    const char* begin = reinterpret_cast<const char*>(file.data());
    const char* end = begin + file.size();
    const usize ranges = parallelRangeCount(file.size(), kParallelGrainBytes);
    const bool facets = nextFacet(begin, end) != end;

    std::vector<AsciiPart> parts(ranges);
    parallelFor(ranges, [&](usize range) {
        const char* first = begin + file.size() * range / ranges;
        const char* last = begin + file.size() * (range + 1) / ranges;
        const auto start = [&](const char* p) {
            return facets ? nextFacet(p == begin ? p : nextLine(p - 1, end), end)
                          : (p == begin ? p : nextLine(p - 1, end));
        };
        first = range == 0 ? begin : start(first);
        last = range + 1 == ranges ? end : start(last);
        if (first < last) {
            parts[range].corners.reserve(usize(last - first) / 16);
            if (facets) {
                parseAsciiFacets(first, last, parts[range]);
            } else {
                parseAsciiVertices(first, last, parts[range].corners);
            }
        }
    });

    usize total = 0;
    u32 dropped = 0;
    for (const AsciiPart& part : parts) {
        total += part.corners.size();
        dropped += part.dropped;
    }
    soup.corners.resize(total);
    // Numbers are kept only where a facet was dropped: otherwise each is its place.
    if (dropped != 0) {
        soup.numbers.resize(total / kFloatsPerTriangle);
    }
    usize offset = 0;
    u32 facetBase = 0;
    for (const AsciiPart& part : parts) {
        if (!part.corners.empty()) {
            std::memcpy(soup.corners.data() + offset, part.corners.data(),
                        part.corners.size() * sizeof(float));
        }
        if (dropped != 0) {
            for (usize t = 0; t < part.numbers.size(); ++t) {
                soup.numbers[offset / kFloatsPerTriangle + t] = facetBase + part.numbers[t];
            }
        }
        offset += part.corners.size();
        facetBase += part.facets;
    }
    if (dropped != 0) {
        soup.warnings.push_back(
            fmt("Dropped {} facets that were not three readable corners.", dropped));
    }
}

// Copies `count` whole records' corners into `out`, skipping each record's normal and attribute.
void copyRecords(const u8* records, usize count, float* out) {
    parallelRanges(count, 1 << 16, [&](usize first, usize last, usize) {
        const u8* record = records + first * kBinaryRecordSize;
        float* corners = out + first * kFloatsPerTriangle;
        for (usize t = first; t < last; ++t) {
            std::memcpy(corners, record + kNormalSize, kCornersSize);
            record += kBinaryRecordSize;
            corners += kFloatsPerTriangle;
        }
    });
}

void parseBinary(std::span<const u8> file, usize triangles, std::vector<float>& corners) {
    corners.resize(triangles * kFloatsPerTriangle);
    copyRecords(file.data() + kBinaryHeaderSize, triangles, corners.data());
}

u32 readCount(std::span<const u8> file) {
    u32 count = 0;
    std::memcpy(&count, file.data() + kBinaryHeaderSize - sizeof(u32), sizeof(u32));
    return count;
}

// True if the start of the file reads like ASCII STL. Binary files often begin with "solid" too, so
// the word alone proves nothing, and a `facet` or `vertex` keyword must also appear early on.
bool looksAscii(std::span<const u8> file) {
    const std::string_view head(reinterpret_cast<const char*>(file.data()),
                                std::min<usize>(file.size(), 4096));
    return head.find("solid") != std::string_view::npos &&
           (head.find("facet") != std::string_view::npos ||
            head.find("vertex") != std::string_view::npos);
}

// Removes triangles containing NaN or infinity, which would poison bounds and quantisation. The
// ones kept keep their numbers in the file.
usize dropNonFinite(TriangleSoup& soup) {
    std::vector<float>& corners = soup.corners;
    const usize triangles = corners.size() / kFloatsPerTriangle;
    usize kept = 0;
    for (usize t = 0; t < triangles; ++t) {
        const float* source = corners.data() + t * kFloatsPerTriangle;
        bool finite = true;
        for (usize i = 0; i < kFloatsPerTriangle; ++i) {
            finite = finite && std::isfinite(source[i]);
        }
        if (!finite && soup.numbers.empty()) {
            // The first dropped: from here on numbers are no longer places.
            soup.numbers.resize(triangles);
            for (usize n = 0; n < triangles; ++n) {
                soup.numbers[n] = u32(n);
            }
        }
        if (finite) {
            if (kept != t) {
                std::memmove(corners.data() + kept * kFloatsPerTriangle, source,
                             kFloatsPerTriangle * sizeof(float));
                if (!soup.numbers.empty()) {
                    soup.numbers[kept] = soup.numbers[t];
                }
            }
            ++kept;
        }
    }
    corners.resize(kept * kFloatsPerTriangle);
    if (!soup.numbers.empty()) {
        soup.numbers.resize(kept);
    }
    return triangles - kept;
}

// Drops what cannot be drawn, and fails if nothing is left.
bool finishSoup(TriangleSoup& soup, std::string& error) {
    if (const usize dropped = dropNonFinite(soup); dropped != 0) {
        soup.warnings.push_back(fmt("Dropped {} triangles with invalid coordinates.", dropped));
    }
    if (soup.corners.empty()) {
        error = "This STL file has no triangles.";
        return false;
    }
    return true;
}

} // namespace

bool readStl(std::span<const u8> file, TriangleSoup& soup, std::string& error) {
    static_assert(std::endian::native == std::endian::little);

    if (file.empty()) {
        error = "This file is empty.";
        return false;
    }

    const usize declared = file.size() >= kBinaryHeaderSize ? readCount(file) : 0;
    const bool exactBinary = file.size() >= kBinaryHeaderSize &&
                             (file.size() - kBinaryHeaderSize) / kBinaryRecordSize == declared &&
                             (file.size() - kBinaryHeaderSize) % kBinaryRecordSize == 0;

    if (exactBinary) {
        parseBinary(file, declared, soup.corners);
    } else if (looksAscii(file)) {
        parseAscii(file, soup);
        const usize stray = soup.corners.size() % kFloatsPerTriangle;
        if (stray != 0) {
            soup.corners.resize(soup.corners.size() - stray);
            soup.warnings.push_back("The file ended partway through a triangle.");
        }
    } else if (file.size() >= kBinaryHeaderSize &&
               declared <= (file.size() - kBinaryHeaderSize) / kBinaryRecordSize && declared > 0) {
        parseBinary(file, declared, soup.corners);
        soup.warnings.push_back("The file has extra data after its last triangle.");
    } else {
        error = "This does not look like an STL file.";
        return false;
    }

    return finishSoup(soup, error);
}

bool StlPieces::begin(std::span<const u8> head, u64 fileSize) {
    if (fileSize < kBinaryHeaderSize || head.size() < kBinaryHeaderSize) {
        return false;
    }
    const u64 declared = readCount(head);
    if ((fileSize - kBinaryHeaderSize) % kBinaryRecordSize != 0 ||
        (fileSize - kBinaryHeaderSize) / kBinaryRecordSize != declared) {
        return false;
    }
    fileSize_ = fileSize;
    corners_.resize(usize(declared) * kFloatsPerTriangle);
    return true;
}

void StlPieces::append(std::span<const u8> bytes) {
    // The header.
    if (received_ < kBinaryHeaderSize) {
        const usize skip = usize(std::min<u64>(kBinaryHeaderSize - received_, bytes.size()));
        received_ += skip;
        bytes = bytes.subspan(skip);
    }
    received_ += bytes.size();
    // A record begun in the last piece.
    if (partialSize_ != 0) {
        const usize take = std::min(kBinaryRecordSize - partialSize_, bytes.size());
        std::memcpy(partial_.data() + partialSize_, bytes.data(), take);
        partialSize_ += take;
        bytes = bytes.subspan(take);
        if (partialSize_ < kBinaryRecordSize) {
            return;
        }
        if (next_ < corners_.size() / kFloatsPerTriangle) {
            copyRecords(partial_.data(), 1, corners_.data() + next_ * kFloatsPerTriangle);
            ++next_;
        }
        partialSize_ = 0;
    }
    const usize whole =
        std::min(bytes.size() / kBinaryRecordSize, corners_.size() / kFloatsPerTriangle - next_);
    copyRecords(bytes.data(), whole, corners_.data() + next_ * kFloatsPerTriangle);
    next_ += whole;
    bytes = bytes.subspan(whole * kBinaryRecordSize);
    // The start of a record the next piece completes; anything past the last record is ignored,
    // and finish finds the size wrong.
    partialSize_ = std::min(bytes.size(), kBinaryRecordSize - 1);
    std::memcpy(partial_.data(), bytes.data(), partialSize_);
}

bool StlPieces::finish(TriangleSoup& soup, std::string& error) {
    if (fileSize_ == 0 || received_ != fileSize_ || next_ * kFloatsPerTriangle != corners_.size()) {
        error = "The STL file ended early.";
        return false;
    }
    soup.corners = std::move(corners_);
    return finishSoup(soup, error);
}

} // namespace geo::import
