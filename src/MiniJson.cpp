#include "MiniJson.h"

#include <limits>

namespace zb::json {
namespace {

constexpr int kMaxDepth = 64;

bool IsDigit(wchar_t ch) { return ch >= L'0' && ch <= L'9'; }

bool IsHexDigit(wchar_t ch) {
    return (ch >= L'0' && ch <= L'9') ||
           (ch >= L'a' && ch <= L'f') ||
           (ch >= L'A' && ch <= L'F');
}

int HexValue(wchar_t ch) {
    if (ch >= L'0' && ch <= L'9') return ch - L'0';
    if (ch >= L'a' && ch <= L'f') return ch - L'a' + 10;
    return ch - L'A' + 10;
}

bool IsHighSurrogate(wchar_t ch) {
    return ch >= 0xD800 && ch <= 0xDBFF;
}

bool IsLowSurrogate(wchar_t ch) {
    return ch >= 0xDC00 && ch <= 0xDFFF;
}

class Parser {
public:
    explicit Parser(std::wstring_view input) : input_(input) {}

    bool ParseDocument(Value* output, std::wstring* error) {
        SkipWhitespace();
        if (!ParseValue(output, 0)) {
            if (error) *error = error_;
            return false;
        }
        SkipWhitespace();
        if (position_ != input_.size()) {
            if (error) *error = L"JSON 末尾存在多余内容";
            return false;
        }
        return true;
    }

private:
    bool Fail(const wchar_t* message) {
        if (error_.empty()) {
            error_ = std::wstring(message) + L"（偏移 " +
                     std::to_wstring(position_) + L"）";
        }
        return false;
    }

    void SkipWhitespace() {
        while (position_ < input_.size()) {
            const wchar_t ch = input_[position_];
            if (ch != L' ' && ch != L'\t' && ch != L'\r' && ch != L'\n') {
                break;
            }
            ++position_;
        }
    }

    bool ParseValue(Value* output, int depth) {
        if (depth > kMaxDepth) return Fail(L"JSON 嵌套层级过深");
        if (position_ >= input_.size()) return Fail(L"JSON 值不完整");
        const wchar_t ch = input_[position_];
        if (ch == L'{') return ParseObject(output, depth);
        if (ch == L'[') return ParseArray(output, depth);
        if (ch == L'"') {
            std::wstring text;
            if (!ParseString(&text)) return false;
            *output = Value::MakeString(std::move(text));
            return true;
        }
        if (ch == L't' && MatchLiteral(L"true")) {
            *output = Value::MakeBool(true);
            return true;
        }
        if (ch == L'f' && MatchLiteral(L"false")) {
            *output = Value::MakeBool(false);
            return true;
        }
        if (ch == L'n' && MatchLiteral(L"null")) {
            *output = Value::MakeNull();
            return true;
        }
        if (ch == L'-' || IsDigit(ch)) return ParseNumber(output);
        return Fail(L"无法识别的 JSON 值");
    }

    bool MatchLiteral(std::wstring_view literal) {
        if (input_.substr(position_, literal.size()) != literal) {
            return Fail(L"JSON 字面量无效");
        }
        position_ += literal.size();
        return true;
    }

    bool ParseObject(Value* output, int depth) {
        ++position_;
        Value object = Value::MakeObject();
        SkipWhitespace();
        if (position_ < input_.size() && input_[position_] == L'}') {
            ++position_;
            *output = std::move(object);
            return true;
        }
        for (;;) {
            SkipWhitespace();
            if (position_ >= input_.size() || input_[position_] != L'"') {
                return Fail(L"JSON 对象键必须是字符串");
            }
            std::wstring key;
            if (!ParseString(&key)) return false;
            for (const auto& entry : object.object) {
                if (entry.first == key) return Fail(L"JSON 对象包含重复键");
            }
            SkipWhitespace();
            if (position_ >= input_.size() || input_[position_] != L':') {
                return Fail(L"JSON 对象缺少冒号");
            }
            ++position_;
            SkipWhitespace();
            Value value;
            if (!ParseValue(&value, depth + 1)) return false;
            object.object.emplace_back(std::move(key), std::move(value));
            SkipWhitespace();
            if (position_ >= input_.size()) return Fail(L"JSON 对象未闭合");
            if (input_[position_] == L'}') {
                ++position_;
                *output = std::move(object);
                return true;
            }
            if (input_[position_] != L',') return Fail(L"JSON 对象缺少逗号");
            ++position_;
        }
    }

    bool ParseArray(Value* output, int depth) {
        ++position_;
        Value array = Value::MakeArray();
        SkipWhitespace();
        if (position_ < input_.size() && input_[position_] == L']') {
            ++position_;
            *output = std::move(array);
            return true;
        }
        for (;;) {
            SkipWhitespace();
            Value value;
            if (!ParseValue(&value, depth + 1)) return false;
            array.array.push_back(std::move(value));
            SkipWhitespace();
            if (position_ >= input_.size()) return Fail(L"JSON 数组未闭合");
            if (input_[position_] == L']') {
                ++position_;
                *output = std::move(array);
                return true;
            }
            if (input_[position_] != L',') return Fail(L"JSON 数组缺少逗号");
            ++position_;
        }
    }

    bool ParseString(std::wstring* output) {
        if (position_ >= input_.size() || input_[position_] != L'"') {
            return Fail(L"JSON 字符串缺少引号");
        }
        ++position_;
        std::wstring result;
        while (position_ < input_.size()) {
            wchar_t ch = input_[position_++];
            if (ch == L'"') {
                *output = std::move(result);
                return true;
            }
            if (ch < 0x20) return Fail(L"JSON 字符串含未转义控制字符");
            if (ch != L'\\') {
                result.push_back(ch);
                continue;
            }
            if (position_ >= input_.size()) return Fail(L"JSON 转义不完整");
            const wchar_t escaped = input_[position_++];
            switch (escaped) {
                case L'"': result.push_back(L'"'); break;
                case L'\\': result.push_back(L'\\'); break;
                case L'/': result.push_back(L'/'); break;
                case L'b': result.push_back(L'\b'); break;
                case L'f': result.push_back(L'\f'); break;
                case L'n': result.push_back(L'\n'); break;
                case L'r': result.push_back(L'\r'); break;
                case L't': result.push_back(L'\t'); break;
                case L'u': {
                    wchar_t first = 0;
                    if (!ParseHexUnit(&first)) return false;
                    if (IsHighSurrogate(first)) {
                        if (position_ + 2 > input_.size() ||
                            input_[position_] != L'\\' ||
                            input_[position_ + 1] != L'u') {
                            return Fail(L"JSON 高代理项缺少低代理项");
                        }
                        position_ += 2;
                        wchar_t second = 0;
                        if (!ParseHexUnit(&second)) return false;
                        if (!IsLowSurrogate(second)) {
                            return Fail(L"JSON 代理项配对无效");
                        }
                        result.push_back(first);
                        result.push_back(second);
                    } else if (IsLowSurrogate(first)) {
                        return Fail(L"JSON 低代理项没有高代理项");
                    } else {
                        result.push_back(first);
                    }
                    break;
                }
                default:
                    return Fail(L"JSON 转义字符无效");
            }
        }
        return Fail(L"JSON 字符串未闭合");
    }

    bool ParseHexUnit(wchar_t* output) {
        if (position_ + 4 > input_.size()) return Fail(L"JSON Unicode 转义不完整");
        unsigned value = 0;
        for (int index = 0; index < 4; ++index) {
            const wchar_t ch = input_[position_ + index];
            if (!IsHexDigit(ch)) return Fail(L"JSON Unicode 转义无效");
            value = value * 16u + static_cast<unsigned>(HexValue(ch));
        }
        position_ += 4;
        *output = static_cast<wchar_t>(value);
        return true;
    }

    bool ParseNumber(Value* output) {
        const std::size_t start = position_;
        if (input_[position_] == L'-') ++position_;
        if (position_ >= input_.size()) return Fail(L"JSON 数字不完整");
        if (input_[position_] == L'0') {
            ++position_;
            if (position_ < input_.size() && IsDigit(input_[position_])) {
                return Fail(L"JSON 数字不能有前导零");
            }
        } else if (input_[position_] >= L'1' && input_[position_] <= L'9') {
            while (position_ < input_.size() && IsDigit(input_[position_])) {
                ++position_;
            }
        } else {
            return Fail(L"JSON 数字无效");
        }
        if (position_ < input_.size() && input_[position_] == L'.') {
            ++position_;
            if (position_ >= input_.size() || !IsDigit(input_[position_])) {
                return Fail(L"JSON 小数部分不完整");
            }
            while (position_ < input_.size() && IsDigit(input_[position_])) {
                ++position_;
            }
        }
        if (position_ < input_.size() &&
            (input_[position_] == L'e' || input_[position_] == L'E')) {
            ++position_;
            if (position_ < input_.size() &&
                (input_[position_] == L'+' || input_[position_] == L'-')) {
                ++position_;
            }
            if (position_ >= input_.size() || !IsDigit(input_[position_])) {
                return Fail(L"JSON 指数部分不完整");
            }
            while (position_ < input_.size() && IsDigit(input_[position_])) {
                ++position_;
            }
        }
        *output = Value::MakeNumber(
            std::wstring(input_.substr(start, position_ - start)));
        return true;
    }

    std::wstring_view input_;
    std::size_t position_ = 0;
    std::wstring error_;
};

void AppendEscapedString(const std::wstring& text, std::wstring* output) {
    static constexpr wchar_t kHex[] = L"0123456789abcdef";
    output->push_back(L'"');
    for (const wchar_t ch : text) {
        switch (ch) {
            case L'"': *output += L"\\\""; break;
            case L'\\': *output += L"\\\\"; break;
            case L'\b': *output += L"\\b"; break;
            case L'\f': *output += L"\\f"; break;
            case L'\n': *output += L"\\n"; break;
            case L'\r': *output += L"\\r"; break;
            case L'\t': *output += L"\\t"; break;
            default:
                if (ch < 0x20) {
                    *output += L"\\u00";
                    output->push_back(kHex[(ch >> 4) & 0x0F]);
                    output->push_back(kHex[ch & 0x0F]);
                } else {
                    output->push_back(ch);
                }
                break;
        }
    }
    output->push_back(L'"');
}

void AppendStringified(const Value& value, std::wstring* output) {
    switch (value.type) {
        case Value::Type::Null: *output += L"null"; break;
        case Value::Type::Boolean: *output += value.boolean ? L"true" : L"false"; break;
        case Value::Type::Number: *output += value.scalar; break;
        case Value::Type::String: AppendEscapedString(value.scalar, output); break;
        case Value::Type::Array:
            output->push_back(L'[');
            for (std::size_t index = 0; index < value.array.size(); ++index) {
                if (index) output->push_back(L',');
                AppendStringified(value.array[index], output);
            }
            output->push_back(L']');
            break;
        case Value::Type::Object:
            output->push_back(L'{');
            for (std::size_t index = 0; index < value.object.size(); ++index) {
                if (index) output->push_back(L',');
                AppendEscapedString(value.object[index].first, output);
                output->push_back(L':');
                AppendStringified(value.object[index].second, output);
            }
            output->push_back(L'}');
            break;
    }
}

}  // namespace

Value Value::MakeNull() { return Value{}; }

Value Value::MakeBool(bool value) {
    Value result;
    result.type = Type::Boolean;
    result.boolean = value;
    return result;
}

Value Value::MakeNumber(std::wstring number) {
    Value result;
    result.type = Type::Number;
    result.scalar = std::move(number);
    return result;
}

Value Value::MakeString(std::wstring text) {
    Value result;
    result.type = Type::String;
    result.scalar = std::move(text);
    return result;
}

Value Value::MakeArray() {
    Value result;
    result.type = Type::Array;
    return result;
}

Value Value::MakeObject() {
    Value result;
    result.type = Type::Object;
    return result;
}

const Value* Value::Find(std::wstring_view key) const {
    if (type != Type::Object) return nullptr;
    for (const auto& entry : object) {
        if (entry.first == key) return &entry.second;
    }
    return nullptr;
}

Value* Value::Find(std::wstring_view key) {
    if (type != Type::Object) return nullptr;
    for (auto& entry : object) {
        if (entry.first == key) return &entry.second;
    }
    return nullptr;
}

void Value::Set(std::wstring key, Value value) {
    if (type != Type::Object) {
        type = Type::Object;
        scalar.clear();
        array.clear();
        boolean = false;
    }
    if (Value* existing = Find(key)) {
        *existing = std::move(value);
        return;
    }
    object.emplace_back(std::move(key), std::move(value));
}

void Value::Push(Value value) {
    if (type != Type::Array) {
        type = Type::Array;
        scalar.clear();
        object.clear();
        boolean = false;
    }
    array.push_back(std::move(value));
}

bool Parse(std::wstring_view text, Value* value, std::wstring* error) {
    if (!value) {
        if (error) *error = L"JSON 输出指针为空";
        return false;
    }
    Parser parser(text);
    return parser.ParseDocument(value, error);
}

std::wstring Stringify(const Value& value) {
    std::wstring output;
    AppendStringified(value, &output);
    return output;
}

bool TryUnsignedInteger(const Value& value, std::uint64_t* output) {
    if (!output) return false;
    std::wstring_view text;
    if (value.IsNumber() || value.IsString()) {
        text = value.scalar;
    } else {
        return false;
    }
    if (text.empty()) return false;
    std::uint64_t parsed = 0;
    for (const wchar_t ch : text) {
        if (!IsDigit(ch)) return false;
        const std::uint64_t digit =
            static_cast<std::uint64_t>(ch - L'0');
        if (parsed >
            ((std::numeric_limits<std::uint64_t>::max)() - digit) / 10) {
            return false;
        }
        parsed = parsed * 10 + digit;
    }
    *output = parsed;
    return true;
}

}  // namespace zb::json
