#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace zb {

enum class TextEncoding {
    Auto,
    Utf8,
    Gbk,
    Oem,
    Ansi,
    Utf16LE,
    Raw,
};

const wchar_t* TextEncodingWireName(TextEncoding encoding);
const wchar_t* TextEncodingDisplayName(TextEncoding encoding);
bool ParseTextEncoding(std::wstring_view text, TextEncoding* encoding);

std::wstring Base64Encode(const std::uint8_t* data, std::size_t size);
std::wstring Base64Encode(const std::vector<std::uint8_t>& data);
bool Base64Decode(std::wstring_view text, std::vector<std::uint8_t>* output);

std::wstring DecodeTextBytes(const std::vector<std::uint8_t>& bytes,
                             TextEncoding encoding);
std::vector<std::uint8_t> EncodeText(const std::wstring& text,
                                     TextEncoding encoding);

class StreamingTextDecoder {
public:
    explicit StreamingTextDecoder(TextEncoding encoding = TextEncoding::Auto);

    void Reset(TextEncoding encoding);
    std::wstring Decode(const std::uint8_t* data, std::size_t size);
    std::wstring Decode(const std::vector<std::uint8_t>& bytes);
    std::wstring Flush();

private:
    TextEncoding encoding_ = TextEncoding::Auto;
    std::vector<std::uint8_t> pending_;
};

}  // namespace zb
