#pragma once

#include <cstdlib>
#include <optional>
#include <string_view>
#include <utility>

#include "engine/core/Defines.hpp"

// A small JSON reader for the cooker's source files (the MakeHuman rig,
// weights and metadata). Reads the whole document into a tree; objects keep
// their members in file order. No writer, no streaming: sources are a few
// megabytes at most and are read once per cook.

namespace cooker::json {

struct Value {
    enum class Kind { Null, Bool, Number, String, Array, Object };

    Kind kind { Kind::Null };
    bool boolean { false };
    f64 number { 0.0 };
    str string;
    vector<Value> items;                    // Array
    vector<std::pair<str, Value>> members;  // Object

    bool isObject() const { return kind == Kind::Object; }
    bool isArray() const { return kind == Kind::Array; }
    bool isString() const { return kind == Kind::String; }
    bool isNumber() const { return kind == Kind::Number; }

    // Member of an object, nullptr when absent or when this is no object.
    const Value* find(std::string_view key) const {
        for (const auto& [name, value] : members) {
            if (name == key) {
                return &value;
            }
        }
        return nullptr;
    }
    // The string of member `key`, "" when absent.
    str text(std::string_view key) const {
        const Value* value = find(key);
        return value && value->isString() ? value->string : str {};
    }
};

namespace detail {

struct Parser {
    std::string_view source;
    size_t at { 0 };
    bool failed { false };

    void skipSpace() {
        while (at < source.size() &&
               (source[at] == ' ' || source[at] == '\n' ||
                source[at] == '\t' || source[at] == '\r')) {
            ++at;
        }
    }
    bool take(char expected) {
        skipSpace();
        if (at < source.size() && source[at] == expected) {
            ++at;
            return true;
        }
        return false;
    }
    bool takeWord(std::string_view word) {
        if (source.substr(at, word.size()) == word) {
            at += word.size();
            return true;
        }
        return false;
    }

    str parseString() {
        str out;
        while (at < source.size() && source[at] != '"') {
            char c = source[at++];
            if (c == '\\' && at < source.size()) {
                const char escape = source[at++];
                switch (escape) {
                case 'n': c = '\n'; break;
                case 't': c = '\t'; break;
                case 'r': c = '\r'; break;
                case 'b': c = '\b'; break;
                case 'f': c = '\f'; break;
                case 'u':
                    // The sources are ASCII; a \u escape is kept verbatim.
                    out += "\\u";
                    continue;
                default: c = escape; break;
                }
            }
            out += c;
        }
        if (at >= source.size()) {
            failed = true;
        } else {
            ++at; // closing quote
        }
        return out;
    }

    Value parseValue() {
        Value value;
        skipSpace();
        if (at >= source.size()) {
            failed = true;
            return value;
        }
        const char c = source[at];
        if (c == '{') {
            ++at;
            value.kind = Value::Kind::Object;
            if (take('}')) {
                return value;
            }
            do {
                if (!take('"')) {
                    failed = true;
                    return value;
                }
                str key = parseString();
                if (!take(':')) {
                    failed = true;
                    return value;
                }
                value.members.emplace_back(std::move(key), parseValue());
            } while (!failed && take(','));
            if (!take('}')) {
                failed = true;
            }
        } else if (c == '[') {
            ++at;
            value.kind = Value::Kind::Array;
            if (take(']')) {
                return value;
            }
            do {
                value.items.push_back(parseValue());
            } while (!failed && take(','));
            if (!take(']')) {
                failed = true;
            }
        } else if (c == '"') {
            ++at;
            value.kind = Value::Kind::String;
            value.string = parseString();
        } else if (takeWord("true")) {
            value.kind = Value::Kind::Bool;
            value.boolean = true;
        } else if (takeWord("false")) {
            value.kind = Value::Kind::Bool;
        } else if (takeWord("null")) {
            value.kind = Value::Kind::Null;
        } else {
            // strtod needs a terminated buffer: numbers are short.
            const str text { source.substr(at, 48) };
            char* end = nullptr;
            value.number = std::strtod(text.c_str(), &end);
            if (end == text.c_str()) {
                failed = true;
            } else {
                value.kind = Value::Kind::Number;
                at += static_cast<size_t>(end - text.c_str());
            }
        }
        return value;
    }
};

} // namespace detail

inline std::optional<Value> parse(std::string_view source) {
    detail::Parser parser { source };
    Value root = parser.parseValue();
    parser.skipSpace();
    if (parser.failed || parser.at != source.size()) {
        return std::nullopt;
    }
    return root;
}

} // namespace cooker::json
