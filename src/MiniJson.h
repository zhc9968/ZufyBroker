#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace zb::json {

struct Value {
    enum class Type {
        Null,
        Boolean,
        Number,
        String,
        Array,
        Object,
    };

    Type type = Type::Null;
    bool boolean = false;
    std::wstring scalar;
    std::vector<Value> array;
    std::vector<std::pair<std::wstring, Value>> object;

    static Value MakeNull();
    static Value MakeBool(bool value);
    static Value MakeNumber(std::wstring number);
    static Value MakeString(std::wstring text);
    static Value MakeArray();
    static Value MakeObject();

    bool IsNull() const { return type == Type::Null; }
    bool IsBool() const { return type == Type::Boolean; }
    bool IsNumber() const { return type == Type::Number; }
    bool IsString() const { return type == Type::String; }
    bool IsArray() const { return type == Type::Array; }
    bool IsObject() const { return type == Type::Object; }

    const Value* Find(std::wstring_view key) const;
    Value* Find(std::wstring_view key);
    void Set(std::wstring key, Value value);
    void Push(Value value);
};

bool Parse(std::wstring_view text, Value* value,
           std::wstring* error = nullptr);
std::wstring Stringify(const Value& value);
bool TryUnsignedInteger(const Value& value, std::uint64_t* output);

}  // namespace zb::json
