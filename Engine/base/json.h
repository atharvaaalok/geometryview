// A small JSON value, for the files the engine keeps beside its caches (a file's facts, a picture's
// note, a folder's last listing) and the cases tests share with the browser. Not a general
// library: numbers are doubles, objects keep their order, and nothing throws.
#pragma once

#include "base/types.h"

#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace geo::json {

class Value {
public:
    enum class Kind : u8 { Null, Bool, Number, String, Array, Object };
    using Member = std::pair<std::string, Value>;

    Value() = default;
    Value(bool value) : kind_(Kind::Bool), number_(value ? 1.0 : 0.0) {}
    Value(double value) : kind_(Kind::Number), number_(value) {}
    Value(int value) : kind_(Kind::Number), number_(value) {}
    Value(u32 value) : kind_(Kind::Number), number_(value) {}
    Value(u64 value) : kind_(Kind::Number), number_(double(value)) {}
    Value(i64 value) : kind_(Kind::Number), number_(double(value)) {}
    Value(std::string value) : kind_(Kind::String), text_(std::move(value)) {}
    Value(std::string_view value) : kind_(Kind::String), text_(value) {}
    Value(const char* value) : kind_(Kind::String), text_(value) {}

    static Value array() {
        Value v;
        v.kind_ = Kind::Array;
        return v;
    }
    static Value object() {
        Value v;
        v.kind_ = Kind::Object;
        return v;
    }

    Kind kind() const { return kind_; }
    bool isNull() const { return kind_ == Kind::Null; }
    bool isNumber() const { return kind_ == Kind::Number; }
    bool isString() const { return kind_ == Kind::String; }
    bool isArray() const { return kind_ == Kind::Array; }
    bool isObject() const { return kind_ == Kind::Object; }

    /// The value as each type, or `fallback` when it is another.
    bool asBool(bool fallback = false) const {
        return kind_ == Kind::Bool ? number_ != 0.0 : fallback;
    }
    double asNumber(double fallback = 0.0) const {
        return kind_ == Kind::Number ? number_ : fallback;
    }
    const std::string& asString() const;

    /// An array's items or an object's members; empty for anything else.
    const std::vector<Value>& items() const;
    const std::vector<Member>& members() const;

    /// A member by name, or a null value when there is none.
    const Value& operator[](std::string_view name) const;
    /// An item by index, or a null value past the end.
    const Value& operator[](usize index) const;
    usize size() const;

    /// Appends to an array, or sets a member of an object (replacing one of the same name).
    Value& push(Value value);
    Value& set(std::string_view name, Value value);

    /// Compact JSON text. Numbers that are whole print without a fraction.
    std::string write() const;

private:
    Kind kind_ = Kind::Null;
    double number_ = 0.0;
    std::string text_;
    std::vector<Value> items_;
    std::vector<Member> members_;
};

/// How much of `text` a parse takes on, so untrusted text can neither exhaust the stack nor build
/// a tree many times its own size. Text over a limit is refused whole.
struct Limits {
    usize bytes = usize(-1);  // the text
    int depth = 64;           // nesting
    usize values = usize(-1); // values of every kind, the document's own included
    usize string = usize(-1); // bytes of one string or member name, as decoded
};

/// Parses `text`. Returns false and sets `error` if it is not one JSON value, or breaks a limit.
bool parse(std::string_view text, Value& value, std::string& error, const Limits& limits = {});

/// Reads JSON a value at a time, keeping nothing but what its caller takes, so a large document of
/// which a reader wants a few fields costs no tree. Each call reads one value; once anything is
/// wrong, every call after fails, and `error` says what and where.
///
///     reader.beginObject();
///     while (reader.nextMember(name)) {
///         if (name == "title") reader.string(title); else reader.skip();
///     }
class Reader {
public:
    enum class Kind : u8 { Null, Bool, Number, String, Array, Object, Error };

    explicit Reader(std::string_view text, const Limits& limits = {});

    /// What the next value is, without reading it: Error at the end of a container or the text,
    /// at anything that is not a value, or after a failure.
    Kind peek();

    bool null();
    bool boolean(bool& out);
    bool number(double& out);
    bool string(std::string& out);
    /// Skips the next value, whatever it is, and all it holds. A string skipped is not limited in
    /// length, being kept nowhere; a member's name is.
    bool skip();
    /// Skips the next value as `skip` does, and gives its text, to be read again whole.
    bool raw(std::string_view& out);

    /// Enters an object. `nextMember` then gives each member's name, after which its value must be
    /// read or skipped, and returns false once the object has ended (or on a failure).
    bool beginObject();
    bool nextMember(std::string& name);
    /// Enters an array. `nextItem` returns true before each item, which must be read or skipped,
    /// and false once the array has ended (or on a failure).
    bool beginArray();
    bool nextItem();

    /// Whether the document's value has been read whole, with nothing after it but whitespace.
    bool atEnd();

    bool failed() const { return failed_; }
    const std::string& error() const { return error_; }
    /// Fails with `message` and where, unless it has already failed. Returns false.
    bool fail(std::string_view message);

private:
    void skipSpace();
    bool counted();
    bool literal(std::string_view word);
    bool hex4(u32& code);
    // Reads a string into `out`, within the limit if it is to be kept.
    bool scanString(std::string& out, bool keep = true);
    bool open();
    bool next(char close);

    std::string_view text_;
    Limits limits_;
    usize at_ = 0;
    usize values_ = 0;
    std::vector<u8> first_; // per container entered: whether no entry has been read yet
    std::string error_;
    bool failed_ = false;
};

/// Appends `text` as a JSON string literal.
void writeString(std::string& out, std::string_view text);

} // namespace geo::json
