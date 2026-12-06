#include "base/json.h"

#include "base/fmt.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>

namespace geo::json {
namespace {

const Value kNull;
const std::string kEmptyString;
const std::vector<Value> kNoItems;
const std::vector<Value::Member> kNoMembers;

// Builds a value from what `reader` reads next.
bool readValue(Reader& reader, Value& value) {
    switch (reader.peek()) {
    case Reader::Kind::Object: {
        value = Value::object();
        if (!reader.beginObject()) {
            return false;
        }
        std::string name;
        while (reader.nextMember(name)) {
            Value member;
            if (!readValue(reader, member)) {
                return false;
            }
            value.set(name, std::move(member));
        }
        return !reader.failed();
    }
    case Reader::Kind::Array: {
        value = Value::array();
        if (!reader.beginArray()) {
            return false;
        }
        while (reader.nextItem()) {
            Value item;
            if (!readValue(reader, item)) {
                return false;
            }
            value.push(std::move(item));
        }
        return !reader.failed();
    }
    case Reader::Kind::String: {
        std::string text;
        if (!reader.string(text)) {
            return false;
        }
        value = Value(std::move(text));
        return true;
    }
    case Reader::Kind::Number: {
        double number = 0.0;
        if (!reader.number(number)) {
            return false;
        }
        value = Value(number);
        return true;
    }
    case Reader::Kind::Bool: {
        bool flag = false;
        if (!reader.boolean(flag)) {
            return false;
        }
        value = Value(flag);
        return true;
    }
    case Reader::Kind::Null:
        value = Value();
        return reader.null();
    case Reader::Kind::Error:
        break;
    }
    return reader.fail("Expected a value");
}

void writeValue(std::string& out, const Value& value) {
    switch (value.kind()) {
    case Value::Kind::Null:
        out += "null";
        break;
    case Value::Kind::Bool:
        out += value.asBool() ? "true" : "false";
        break;
    case Value::Kind::Number: {
        const double number = value.asNumber();
        if (!std::isfinite(number)) {
            out += "null";
        } else if (number == std::trunc(number) && std::fabs(number) < 9007199254740992.0) {
            out += fmt("{}", i64(number));
        } else {
            out += fmt("{}", number);
        }
        break;
    }
    case Value::Kind::String:
        writeString(out, value.asString());
        break;
    case Value::Kind::Array: {
        out += '[';
        bool first = true;
        for (const Value& item : value.items()) {
            if (!first) {
                out += ',';
            }
            first = false;
            writeValue(out, item);
        }
        out += ']';
        break;
    }
    case Value::Kind::Object: {
        out += '{';
        bool first = true;
        for (const auto& [name, member] : value.members()) {
            if (!first) {
                out += ',';
            }
            first = false;
            writeString(out, name);
            out += ':';
            writeValue(out, member);
        }
        out += '}';
        break;
    }
    }
}

} // namespace

const std::string& Value::asString() const {
    return kind_ == Kind::String ? text_ : kEmptyString;
}

const std::vector<Value>& Value::items() const {
    return kind_ == Kind::Array ? items_ : kNoItems;
}

const std::vector<Value::Member>& Value::members() const {
    return kind_ == Kind::Object ? members_ : kNoMembers;
}

const Value& Value::operator[](std::string_view name) const {
    for (const auto& [key, member] : members()) {
        if (key == name) {
            return member;
        }
    }
    return kNull;
}

const Value& Value::operator[](usize index) const {
    return index < items().size() ? items_[index] : kNull;
}

usize Value::size() const {
    return kind_ == Kind::Array ? items_.size() : kind_ == Kind::Object ? members_.size() : 0;
}

Value& Value::push(Value value) {
    if (kind_ != Kind::Array) {
        *this = array();
    }
    items_.push_back(std::move(value));
    return items_.back();
}

Value& Value::set(std::string_view name, Value value) {
    if (kind_ != Kind::Object) {
        *this = object();
    }
    for (auto& [key, member] : members_) {
        if (key == name) {
            member = std::move(value);
            return member;
        }
    }
    members_.emplace_back(std::string(name), std::move(value));
    return members_.back().second;
}

std::string Value::write() const {
    std::string out;
    writeValue(out, *this);
    return out;
}

bool parse(std::string_view text, Value& value, std::string& error, const Limits& limits) {
    Reader reader(text, limits);
    if (!readValue(reader, value) || !reader.atEnd()) {
        if (!reader.failed()) {
            reader.fail("Unexpected text after the value");
        }
        error = reader.error();
        return false;
    }
    return true;
}

// ---- Reader -------------------------------------------------------------------------------------

Reader::Reader(std::string_view text, const Limits& limits) : text_(text), limits_(limits) {
    if (text_.size() > limits_.bytes) {
        error_ =
            fmt("The JSON is {} bytes, more than the {} allowed.", text_.size(), limits_.bytes);
        failed_ = true;
    }
}

bool Reader::fail(std::string_view message) {
    if (!failed_) {
        failed_ = true;
        error_ = fmt("{} at {}.", message, at_);
    }
    return false;
}

void Reader::skipSpace() {
    while (at_ < text_.size() &&
           (text_[at_] == ' ' || text_[at_] == '\n' || text_[at_] == '\r' || text_[at_] == '\t')) {
        ++at_;
    }
}

bool Reader::counted() {
    if (++values_ > limits_.values) {
        failed_ = true;
        error_ = fmt("The JSON has more than {} values.", limits_.values);
        return false;
    }
    return true;
}

Reader::Kind Reader::peek() {
    if (failed_) {
        return Kind::Error;
    }
    skipSpace();
    if (at_ >= text_.size()) {
        return Kind::Error;
    }
    switch (text_[at_]) {
    case '{':
        return Kind::Object;
    case '[':
        return Kind::Array;
    case '"':
        return Kind::String;
    case 't':
    case 'f':
        return Kind::Bool;
    case 'n':
        return Kind::Null;
    default:
        return (text_[at_] == '-' || (text_[at_] >= '0' && text_[at_] <= '9')) ? Kind::Number
                                                                               : Kind::Error;
    }
}

bool Reader::literal(std::string_view word) {
    if (text_.substr(at_, word.size()) != word) {
        return fail("Expected a value");
    }
    at_ += word.size();
    return true;
}

bool Reader::null() {
    return peek() == Kind::Null && counted() ? literal("null") : fail("Expected null");
}

bool Reader::boolean(bool& out) {
    if (peek() != Kind::Bool || !counted()) {
        return fail("Expected true or false");
    }
    out = text_[at_] == 't';
    return literal(out ? "true" : "false");
}

bool Reader::number(double& out) {
    if (peek() != Kind::Number || !counted()) {
        return fail("Expected a number");
    }
    const usize start = at_;
    const bool negative = text_[at_] == '-';
    if (negative) {
        ++at_;
    }
    // The digits as a whole number, while they fit, and the power of ten they are scaled by.
    u64 whole = 0;
    u32 figures = 0;
    i64 scale = 0;
    const auto digits = [&](bool fraction) {
        const usize from = at_;
        while (at_ < text_.size() && text_[at_] >= '0' && text_[at_] <= '9') {
            if (whole != 0 || text_[at_] != '0') {
                ++figures;
            }
            if (figures <= 19) {
                whole = whole * 10 + u64(text_[at_] - '0');
                scale -= fraction ? 1 : 0;
            } else if (!fraction) {
                ++scale;
            }
            ++at_;
        }
        return at_ > from;
    };
    if (!digits(false)) {
        return fail("Expected a number");
    }
    if (at_ < text_.size() && text_[at_] == '.') {
        ++at_;
        if (!digits(true)) {
            return fail("Expected a number");
        }
    }
    bool exact = figures <= 19;
    if (at_ < text_.size() && (text_[at_] == 'e' || text_[at_] == 'E')) {
        ++at_;
        bool down = false;
        if (at_ < text_.size() && (text_[at_] == '+' || text_[at_] == '-')) {
            down = text_[at_] == '-';
            ++at_;
        }
        const usize from = at_;
        i64 power = 0;
        while (at_ < text_.size() && text_[at_] >= '0' && text_[at_] <= '9') {
            power = std::min<i64>(power * 10 + (text_[at_] - '0'), 100000);
            ++at_;
        }
        if (at_ == from) {
            return fail("Expected a number");
        }
        scale += down ? -power : power;
    }
    // Clinger's fast path: a whole number below 2^53 and a power of ten up to 22 are both exact
    // doubles, so one multiplication or division rounds as strtod would. Most numbers in JSON are
    // such, and WebAssembly's strtod is twenty times slower than this.
    static constexpr double kTens[] = {1e0,  1e1,  1e2,  1e3,  1e4,  1e5,  1e6,  1e7,
                                       1e8,  1e9,  1e10, 1e11, 1e12, 1e13, 1e14, 1e15,
                                       1e16, 1e17, 1e18, 1e19, 1e20, 1e21, 1e22};
    exact = exact && whole <= (u64(1) << 53) && scale >= -22 && scale <= 22;
    if (exact) {
        const double value =
            scale >= 0 ? double(whole) * kTens[scale] : double(whole) / kTens[-scale];
        out = negative ? -value : value;
        return true;
    }
    // Otherwise strtod reads the token whole; it needs a copy that ends, which most fit on the
    // stack. (std::from_chars would need none, but adds 15 KB of tables to the page's engine,
    // where strtod is there already.) Too large a number reads as infinite, too small as 0.
    const usize length = at_ - start;
    char small[64];
    std::string large;
    char* copy = small;
    if (length < sizeof(small)) {
        std::memcpy(small, text_.data() + start, length);
        small[length] = '\0';
    } else {
        large.assign(text_.substr(start, length));
        copy = large.data();
    }
    out = std::strtod(copy, nullptr);
    return true;
}

bool Reader::hex4(u32& code) {
    if (text_.size() - at_ < 4) {
        return false;
    }
    code = 0;
    for (int i = 0; i < 4; ++i) {
        const char c = text_[at_++];
        code <<= 4;
        if (c >= '0' && c <= '9') {
            code |= u32(c - '0');
        } else if (c >= 'a' && c <= 'f') {
            code |= u32(c - 'a' + 10);
        } else if (c >= 'A' && c <= 'F') {
            code |= u32(c - 'A' + 10);
        } else {
            return false;
        }
    }
    return true;
}

namespace {

void appendUtf8(std::string& out, u32 code) {
    if (code < 0x80) {
        out += char(code);
    } else if (code < 0x800) {
        out += char(0xC0 | (code >> 6));
        out += char(0x80 | (code & 0x3F));
    } else if (code < 0x10000) {
        out += char(0xE0 | (code >> 12));
        out += char(0x80 | ((code >> 6) & 0x3F));
        out += char(0x80 | (code & 0x3F));
    } else {
        out += char(0xF0 | (code >> 18));
        out += char(0x80 | ((code >> 12) & 0x3F));
        out += char(0x80 | ((code >> 6) & 0x3F));
        out += char(0x80 | (code & 0x3F));
    }
}

} // namespace

bool Reader::scanString(std::string& out, bool keep) {
    out.clear();
    ++at_; // "
    while (at_ < text_.size()) {
        if (out.size() > limits_.string) {
            if (keep) {
                failed_ = true;
                error_ = fmt("A JSON string is longer than {} bytes.", limits_.string);
                return false;
            }
            out.clear(); // skipped, so not kept, and not limited
        }
        const char c = text_[at_++];
        if (c == '"') {
            return true;
        }
        if (u8(c) < 0x20) {
            return fail("A control character in a string");
        }
        if (c != '\\') {
            out += c;
            continue;
        }
        if (at_ >= text_.size()) {
            break;
        }
        const char e = text_[at_++];
        switch (e) {
        case 'n':
            out += '\n';
            break;
        case 't':
            out += '\t';
            break;
        case 'r':
            out += '\r';
            break;
        case 'b':
            out += '\b';
            break;
        case 'f':
            out += '\f';
            break;
        case '"':
        case '\\':
        case '/':
            out += e;
            break;
        case 'u': {
            u32 code = 0;
            if (!hex4(code)) {
                return fail("A bad escape in a string");
            }
            if (code >= 0xD800 && code < 0xDC00 && text_.substr(at_, 2) == "\\u") {
                at_ += 2;
                u32 low = 0;
                if (!hex4(low) || low < 0xDC00 || low >= 0xE000) {
                    return fail("A bad escape in a string");
                }
                code = 0x10000 + ((code - 0xD800) << 10) + (low - 0xDC00);
            }
            appendUtf8(out, code);
            break;
        }
        default:
            return fail("A bad escape in a string");
        }
    }
    return fail("A string that does not end");
}

bool Reader::string(std::string& out) {
    if (peek() != Kind::String || !counted()) {
        return fail("Expected a string");
    }
    return scanString(out);
}

bool Reader::open() {
    if (first_.size() >= usize(limits_.depth)) {
        failed_ = true;
        error_ = "The JSON is nested too deeply.";
        return false;
    }
    if (!counted()) {
        return false;
    }
    ++at_;
    first_.push_back(1);
    return true;
}

// Before a container's next entry: false at its end, which is passed, or on an error.
bool Reader::next(char close) {
    if (failed_ || first_.empty()) {
        return false;
    }
    skipSpace();
    if (at_ < text_.size() && text_[at_] == close) {
        ++at_;
        first_.pop_back();
        return false;
    }
    if (first_.back() == 0) {
        if (at_ >= text_.size() || text_[at_] != ',') {
            return fail(close == '}' ? "Expected , or }" : "Expected , or ]");
        }
        ++at_;
        skipSpace();
    }
    first_.back() = 0;
    return true;
}

bool Reader::beginObject() {
    return peek() == Kind::Object ? open() : fail("Expected an object");
}

bool Reader::nextMember(std::string& name) {
    if (!next('}')) {
        return false;
    }
    if (at_ >= text_.size() || text_[at_] != '"') {
        return fail("Expected a member's name");
    }
    if (!scanString(name)) {
        return false;
    }
    skipSpace();
    if (at_ >= text_.size() || text_[at_] != ':') {
        return fail("Expected :");
    }
    ++at_;
    return true;
}

bool Reader::beginArray() {
    return peek() == Kind::Array ? open() : fail("Expected an array");
}

bool Reader::nextItem() {
    return next(']');
}

bool Reader::raw(std::string_view& out) {
    if (peek() == Kind::Error) {
        return fail("Expected a value.");
    }
    const usize start = at_;
    if (!skip()) {
        return false;
    }
    out = text_.substr(start, at_ - start);
    return true;
}

bool Reader::skip() {
    switch (peek()) {
    case Kind::Object: {
        if (!beginObject()) {
            return false;
        }
        std::string name;
        while (nextMember(name)) {
            if (!skip()) {
                return false;
            }
        }
        return !failed_;
    }
    case Kind::Array:
        if (!beginArray()) {
            return false;
        }
        while (nextItem()) {
            if (!skip()) {
                return false;
            }
        }
        return !failed_;
    case Kind::String: {
        if (!counted()) {
            return false;
        }
        std::string ignored;
        return scanString(ignored, false);
    }
    case Kind::Number: {
        double ignored = 0.0;
        return number(ignored);
    }
    case Kind::Bool: {
        bool ignored = false;
        return boolean(ignored);
    }
    case Kind::Null:
        return null();
    case Kind::Error:
        break;
    }
    return fail("Expected a value");
}

bool Reader::atEnd() {
    skipSpace();
    return !failed_ && first_.empty() && at_ == text_.size();
}

void writeString(std::string& out, std::string_view text) {
    out += '"';
    for (const char c : text) {
        switch (c) {
        case '"':
            out += "\\\"";
            break;
        case '\\':
            out += "\\\\";
            break;
        case '\n':
            out += "\\n";
            break;
        case '\t':
            out += "\\t";
            break;
        case '\r':
            out += "\\r";
            break;
        default:
            if (u8(c) < 0x20) {
                out += fmt("\\u{:04x}", unsigned(u8(c)));
            } else {
                out += c;
            }
        }
    }
    out += '"';
}

} // namespace geo::json
