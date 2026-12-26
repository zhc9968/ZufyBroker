#include "TextCodec.h"

#include <windows.h>

#include <algorithm>
#include <cstring>
#include <cwctype>
#include <limits>

namespace zb {
namespace {

constexpr wchar_t kBase64Alphabet[] =
    L"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

int DecodeBase64Char(wchar_t ch) {
    if (ch >= L'A' && ch <= L'Z') return ch - L'A';
    if (ch >= L'a' && ch <= L'z') return ch - L'a' + 26;
    if (ch >= L'0' && ch <= L'9') return ch - L'0' + 52;
    if (ch == L'+') return 62;
    if (ch == L'/') return 63;
    return -1;
}

bool ConvertBytes(UINT codePage, DWORD flags,
                  const std::vector<std::uint8_t>& bytes,
                  std::wstring* text) {
    if (bytes.empty()) {
        text->clear();
        return true;
    }
    const int size = static_cast<int>(
        std::min<std::size_t>(bytes.size(),
                              static_cast<std::size_t>(INT_MAX)));
    const char* data = reinterpret_cast<const char*>(bytes.data());
    const int chars =
        MultiByteToWideChar(codePage, flags, data, size, nullptr, 0);
    if (chars <= 0) return false;
    text->resize(static_cast<std::size_t>(chars));
    return MultiByteToWideChar(codePage, flags, data, size, text->data(),
                               chars) > 0;
}

std::vector<std::uint8_t> ConvertText(UINT codePage, DWORD flags,
                                      const std::wstring& text) {
    if (text.empty()) return {};
    const int bytes = WideCharToMultiByte(
        codePage, flags, text.data(), static_cast<int>(text.size()), nullptr,
        0, nullptr, nullptr);
    if (bytes <= 0) return {};
    std::vector<std::uint8_t> output(static_cast<std::size_t>(bytes));
    WideCharToMultiByte(codePage, flags, text.data(),
                        static_cast<int>(text.size()),
                        reinterpret_cast<char*>(output.data()), bytes,
                        nullptr, nullptr);
    return output;
}

}  // namespace

const wchar_t* TextEncodingWireName(TextEncoding encoding) {
    switch (encoding) {
        case TextEncoding::Auto: return L"auto";
        case TextEncoding::Utf8: return L"utf8";
        case TextEncoding::Gbk: return L"gbk";
        case TextEncoding::Oem: return L"oem";
        case TextEncoding::Ansi: return L"ansi";
        case TextEncoding::Utf16LE: return L"utf16le";
        case TextEncoding::Raw: return L"raw";
        default: return L"auto";
    }
}

const wchar_t* TextEncodingDisplayName(TextEncoding encoding) {
    switch (encoding) {
        case TextEncoding::Auto: return L"自动识别";
        case TextEncoding::Utf8: return L"UTF-8";
        case TextEncoding::Gbk: return L"GBK / CP936";
        case TextEncoding::Oem: return L"系统 OEM";
        case TextEncoding::Ansi: return L"系统 ANSI";
        case TextEncoding::Utf16LE: return L"UTF-16 LE";
        case TextEncoding::Raw: return L"原始字节（CLI）";
        default: return L"自动识别";
    }
}

bool ParseTextEncoding(std::wstring_view text, TextEncoding* encoding) {
    if (!encoding) return false;
    auto equal = [text](const wchar_t* value) {
        return _wcsicmp(std::wstring(text).c_str(), value) == 0;
    };
    if (equal(L"auto")) *encoding = TextEncoding::Auto;
    else if (equal(L"utf8") || equal(L"utf-8")) *encoding = TextEncoding::Utf8;
    else if (equal(L"gbk") || equal(L"gb18030") || equal(L"936") ||
             equal(L"cp936")) *encoding = TextEncoding::Gbk;
    else if (equal(L"oem") || equal(L"console")) *encoding = TextEncoding::Oem;
    else if (equal(L"ansi") || equal(L"acp")) *encoding = TextEncoding::Ansi;
    else if (equal(L"utf16le") || equal(L"utf-16le") || equal(L"unicode"))
        *encoding = TextEncoding::Utf16LE;
    else if (equal(L"raw") || equal(L"binary")) *encoding = TextEncoding::Raw;
    else return false;
    return true;
}

std::wstring Base64Encode(const std::uint8_t* data, std::size_t size) {
    if (!data || size == 0) return {};
    std::wstring output;
    output.reserve(((size + 2) / 3) * 4);
    for (std::size_t i = 0; i < size; i += 3) {
        const std::uint32_t a = data[i];
        const std::uint32_t b = i + 1 < size ? data[i + 1] : 0;
        const std::uint32_t c = i + 2 < size ? data[i + 2] : 0;
        const std::uint32_t value = (a << 16) | (b << 8) | c;
        output.push_back(kBase64Alphabet[(value >> 18) & 63]);
        output.push_back(kBase64Alphabet[(value >> 12) & 63]);
        output.push_back(i + 1 < size ? kBase64Alphabet[(value >> 6) & 63]
                                      : L'=');
        output.push_back(i + 2 < size ? kBase64Alphabet[value & 63] : L'=');
    }
    return output;
}

std::wstring Base64Encode(const std::vector<std::uint8_t>& data) {
    return Base64Encode(data.data(), data.size());
}

bool Base64Decode(std::wstring_view text, std::vector<std::uint8_t>* output) {
    if (!output) return false;
    output->clear();
    if (text.empty()) return true;
    if (text.size() % 4 != 0) return false;
    output->reserve(text.size() / 4 * 3);
    for (std::size_t i = 0; i < text.size(); i += 4) {
        const wchar_t c0 = text[i];
        const wchar_t c1 = text[i + 1];
        const wchar_t c2 = text[i + 2];
        const wchar_t c3 = text[i + 3];
        const int v0 = DecodeBase64Char(c0);
        const int v1 = DecodeBase64Char(c1);
        const int v2 = c2 == L'=' ? -2 : DecodeBase64Char(c2);
        const int v3 = c3 == L'=' ? -2 : DecodeBase64Char(c3);
        if (v0 < 0 || v1 < 0 || v2 == -1 || v3 == -1) return false;
        if (v2 == -2 && (v3 != -2 || i + 4 != text.size())) return false;
        if (v3 == -2 && i + 4 != text.size()) return false;
        const std::uint32_t value =
            (static_cast<std::uint32_t>(v0) << 18) |
            (static_cast<std::uint32_t>(v1) << 12) |
            (static_cast<std::uint32_t>(v2 < 0 ? 0 : v2) << 6) |
            static_cast<std::uint32_t>(v3 < 0 ? 0 : v3);
        output->push_back(static_cast<std::uint8_t>((value >> 16) & 0xFF));
        if (v2 >= 0) {
            output->push_back(static_cast<std::uint8_t>((value >> 8) & 0xFF));
        }
        if (v3 >= 0) {
            output->push_back(static_cast<std::uint8_t>(value & 0xFF));
        }
    }
    return true;
}

std::wstring DecodeTextBytes(const std::vector<std::uint8_t>& bytes,
                             TextEncoding encoding) {
    std::wstring text;
    if (bytes.empty()) return {};
    switch (encoding) {
        case TextEncoding::Utf16LE: {
            std::size_t offset =
                bytes.size() >= 2 && bytes[0] == 0xFF && bytes[1] == 0xFE ? 2
                                                                        : 0;
            const std::size_t units = (bytes.size() - offset) / 2;
            text.resize(units);
            memcpy(text.data(), bytes.data() + offset, units * 2);
            return text;
        }
        case TextEncoding::Utf8:
            if (ConvertBytes(CP_UTF8, MB_ERR_INVALID_CHARS, bytes, &text)) {
                return text;
            }
            break;
        case TextEncoding::Gbk:
            if (ConvertBytes(936, 0, bytes, &text)) return text;
            break;
        case TextEncoding::Oem:
            if (ConvertBytes(CP_OEMCP, 0, bytes, &text)) return text;
            break;
        case TextEncoding::Ansi:
            if (ConvertBytes(CP_ACP, 0, bytes, &text)) return text;
            break;
        case TextEncoding::Raw: {
            text.reserve(bytes.size());
            for (std::uint8_t byte : bytes) text.push_back(byte);
            return text;
        }
        case TextEncoding::Auto:
            if (bytes.size() >= 2 && bytes[0] == 0xFF && bytes[1] == 0xFE) {
                return DecodeTextBytes(bytes, TextEncoding::Utf16LE);
            }
            if (ConvertBytes(CP_UTF8, MB_ERR_INVALID_CHARS, bytes, &text)) {
                return text;
            }
            if (ConvertBytes(CP_OEMCP, 0, bytes, &text)) return text;
            if (ConvertBytes(CP_ACP, 0, bytes, &text)) return text;
            break;
    }
    if (ConvertBytes(CP_OEMCP, 0, bytes, &text)) return text;
    return {};
}

std::vector<std::uint8_t> EncodeText(const std::wstring& text,
                                     TextEncoding encoding) {
    if (text.empty()) return {};
    switch (encoding) {
        case TextEncoding::Utf8: return ConvertText(CP_UTF8, 0, text);
        case TextEncoding::Gbk: return ConvertText(936, 0, text);
        case TextEncoding::Oem: return ConvertText(CP_OEMCP, 0, text);
        case TextEncoding::Ansi: return ConvertText(CP_ACP, 0, text);
        case TextEncoding::Utf16LE: {
            std::vector<std::uint8_t> bytes(text.size() * 2);
            memcpy(bytes.data(), text.data(), bytes.size());
            return bytes;
        }
        case TextEncoding::Raw: {
            std::vector<std::uint8_t> bytes(text.size());
            for (std::size_t i = 0; i < text.size(); ++i) {
                bytes[i] = static_cast<std::uint8_t>(text[i] & 0xFF);
            }
            return bytes;
        }
        case TextEncoding::Auto:
        default:
            return ConvertText(CP_UTF8, 0, text);
    }
}

StreamingTextDecoder::StreamingTextDecoder(TextEncoding encoding)
    : encoding_(encoding) {}

void StreamingTextDecoder::Reset(TextEncoding encoding) {
    encoding_ = encoding;
    pending_.clear();
}

std::wstring StreamingTextDecoder::Decode(
    const std::vector<std::uint8_t>& bytes) {
    return Decode(bytes.data(), bytes.size());
}

std::wstring StreamingTextDecoder::Decode(const std::uint8_t* data,
                                          std::size_t size) {
    if ((!data || size == 0) && pending_.empty()) return {};
    std::vector<std::uint8_t> combined;
    combined.reserve(pending_.size() + size);
    combined.insert(combined.end(), pending_.begin(), pending_.end());
    if (size != 0 && data) combined.insert(combined.end(), data, data + size);
    pending_.clear();
    if (combined.empty()) return {};

    std::size_t usable = 0;
    std::wstring decoded;
    switch (encoding_) {
        case TextEncoding::Utf16LE: {
            usable = combined.size() - (combined.size() % 2);
            if (usable > 0) {
                std::vector<std::uint8_t> prefix(
                    combined.begin(),
                    combined.begin() + static_cast<std::ptrdiff_t>(usable));
                decoded = DecodeTextBytes(prefix, encoding_);
            }
            break;
        }
        case TextEncoding::Utf8: {
            const std::size_t maxTrim =
                (std::min)(combined.size(), static_cast<std::size_t>(3));
            bool found = false;
            for (std::size_t trim = 0; trim <= maxTrim; ++trim) {
                const std::size_t candidate = combined.size() - trim;
                if (candidate == 0) break;
                std::vector<std::uint8_t> prefix(
                    combined.begin(),
                    combined.begin() +
                        static_cast<std::ptrdiff_t>(candidate));
                std::wstring text;
                if (ConvertBytes(CP_UTF8, MB_ERR_INVALID_CHARS, prefix,
                                 &text)) {
                    usable = candidate;
                    decoded = std::move(text);
                    found = true;
                    break;
                }
            }
            if (!found && combined.size() > 3) {
                usable = combined.size() - 3;
                std::vector<std::uint8_t> prefix(
                    combined.begin(),
                    combined.begin() +
                        static_cast<std::ptrdiff_t>(usable));
                ConvertBytes(CP_UTF8, 0, prefix, &decoded);
            }
            break;
        }
        case TextEncoding::Gbk:
        case TextEncoding::Oem:
        case TextEncoding::Ansi: {
            const UINT codePage =
                encoding_ == TextEncoding::Gbk
                    ? 936u
                    : encoding_ == TextEncoding::Oem ? GetOEMCP()
                                                     : GetACP();
            std::size_t cursor = 0;
            while (cursor < combined.size()) {
                if (IsDBCSLeadByteEx(codePage, combined[cursor])) {
                    if (cursor + 1 >= combined.size()) break;
                    cursor += 2;
                } else {
                    ++cursor;
                }
            }
            usable = cursor;
            if (usable > 0) {
                std::vector<std::uint8_t> prefix(
                    combined.begin(),
                    combined.begin() + static_cast<std::ptrdiff_t>(usable));
                decoded = DecodeTextBytes(prefix, encoding_);
            }
            break;
        }
        default:
            usable = combined.size();
            decoded = DecodeTextBytes(combined, encoding_);
            break;
    }
    pending_.assign(
        combined.begin() + static_cast<std::ptrdiff_t>(usable),
        combined.end());
    return decoded;
}

std::wstring StreamingTextDecoder::Flush() {
    if (pending_.empty()) return {};
    std::wstring decoded = DecodeTextBytes(pending_, encoding_);
    pending_.clear();
    return decoded;
}

}  // namespace zb
