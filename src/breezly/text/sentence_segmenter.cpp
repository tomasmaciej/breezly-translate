#include "breezly/text/sentence_segmenter.hpp"

#include <array>
#include <cstdint>
#include <string>

namespace breezly {
namespace {

bool is_ascii_space(char c) noexcept {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v';
}

bool is_ascii_alpha(char c) noexcept {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

char to_ascii_lower(char c) noexcept {
    return (c >= 'A' && c <= 'Z') ? static_cast<char>(c + 'a' - 'A') : c;
}

std::uint32_t decode_utf8_at(std::string_view text, std::size_t pos) noexcept {
    if (pos >= text.size()) {
        return 0;
    }
    const auto b0 = static_cast<unsigned char>(text[pos]);
    if (b0 < 0x80) {
        return b0;
    }
    if ((b0 & 0xE0) == 0xC0 && pos + 2 <= text.size()) {
        const auto b1 = static_cast<unsigned char>(text[pos + 1]);
        return ((b0 & 0x1FU) << 6) | (b1 & 0x3FU);
    }
    if ((b0 & 0xF0) == 0xE0 && pos + 3 <= text.size()) {
        const auto b1 = static_cast<unsigned char>(text[pos + 1]);
        const auto b2 = static_cast<unsigned char>(text[pos + 2]);
        return ((b0 & 0x0FU) << 12) | ((b1 & 0x3FU) << 6) | (b2 & 0x3FU);
    }
    if ((b0 & 0xF8) == 0xF0 && pos + 4 <= text.size()) {
        const auto b1 = static_cast<unsigned char>(text[pos + 1]);
        const auto b2 = static_cast<unsigned char>(text[pos + 2]);
        const auto b3 = static_cast<unsigned char>(text[pos + 3]);
        return ((b0 & 0x07U) << 18) | ((b1 & 0x3FU) << 12) | ((b2 & 0x3FU) << 6) | (b3 & 0x3FU);
    }
    return 0xFFFD;
}

bool is_unicode_lowercase_letter(std::uint32_t cp) noexcept {
    if (cp >= 'a' && cp <= 'z') {
        return true;
    }
    if ((cp >= 0x00DF && cp <= 0x00F6) || (cp >= 0x00F8 && cp <= 0x00FF)) {
        return true;
    }
    if (cp >= 0x0101 && cp <= 0x017F) {
        if (cp <= 0x0137) {
            return (cp % 2 == 1);
        }
        if (cp == 0x0138) {
            return true;
        }
        if (cp >= 0x013A && cp <= 0x0148) {
            return (cp % 2 == 0);
        }
        if (cp == 0x0149) {
            return true;
        }
        if (cp >= 0x014B && cp <= 0x0177) {
            return (cp % 2 == 1);
        }
        if (cp >= 0x017A && cp <= 0x017E) {
            return (cp % 2 == 0);
        }
        return cp == 0x017F;
    }
    if (cp == 0x01A1 || cp == 0x01B0 || cp == 0x0219 || cp == 0x021B) {
        return true;
    }
    if ((cp >= 0x1E01 && cp <= 0x1EFF && (cp % 2 == 1)) || (cp >= 0x1E96 && cp <= 0x1E9D)) {
        return true;
    }
    if (cp >= 0x03AC && cp <= 0x03CE) {
        return true;
    }
    if ((cp >= 0x0430 && cp <= 0x045F) || cp == 0x0491) {
        return true;
    }
    return false;
}

std::size_t consume_closing_punctuation(std::string_view text, std::size_t pos) noexcept {
    while (pos < text.size()) {
        const char c = text[pos];
        if (c == '"' || c == '\'' || c == ')' || c == ']' || c == '}') {
            ++pos;
            continue;
        }
        if (pos + 2 <= text.size() && text.substr(pos, 2) == "\xC2\xBB") {
            // Right-pointing double angle quotation mark » (U+00BB)
            pos += 2;
            continue;
        }
        if (pos + 3 <= text.size()) {
            const std::string_view seq = text.substr(pos, 3);
            if (seq == "\xE2\x80\x9D" || seq == "\xE2\x80\x99" || seq == "\xE3\x80\x8B" ||
                seq == "\xE3\x80\x8D" || seq == "\xE3\x80\x8F" || seq == "\xEF\xBC\x89" ||
                seq == "\xE3\x80\x91") {
                pos += 3;
                continue;
            }
        }
        break;
    }
    return pos;
}

bool is_cjk_terminator(std::string_view text, std::size_t pos) noexcept {
    if (pos + 3 > text.size()) {
        return false;
    }
    const std::string_view seq = text.substr(pos, 3);
    return seq == "\xE3\x80\x82" || seq == "\xEF\xBC\x81" || seq == "\xEF\xBC\x9F";
}

bool is_common_abbreviation(std::string_view text, std::size_t dot_pos) {
    static constexpr std::array<std::string_view, 12> kAbbreviations = {
        "mr", "mrs", "ms", "dr", "prof", "sr", "jr", "st", "vs", "etc", "e.g", "i.e",
    };
    if (dot_pos == 0) {
        return false;
    }
    std::size_t start = dot_pos;
    while (start > 0 && (is_ascii_alpha(text[start - 1]) || text[start - 1] == '.')) {
        --start;
    }
    const std::string_view word = text.substr(start, dot_pos - start);
    if (word.empty() || word.size() > 6) {
        return false;
    }
    std::string lowered;
    lowered.reserve(word.size());
    for (char c : word) {
        lowered.push_back(to_ascii_lower(c));
    }
    for (std::string_view abbr : kAbbreviations) {
        if (lowered == abbr) {
            return true;
        }
    }
    return false;
}

}  // namespace

std::vector<std::size_t> DefaultSentenceSegmenter::find_boundaries(std::string_view text) const {
    std::vector<std::size_t> boundaries;
    std::size_t i = 0;
    while (i < text.size()) {
        if (text[i] == '\n') {
            std::size_t next = i + 1;
            if (next < text.size() && text[next] == '\r') {
                ++next;
            }
            if (next < text.size() && text[next] == '\n') {
                std::size_t end = next + 1;
                while (end < text.size() && (text[end] == '\n' || text[end] == '\r')) {
                    ++end;
                }
                boundaries.push_back(end);
                i = end;
                continue;
            }
        }

        if (is_cjk_terminator(text, i)) {
            std::size_t terminator_end = i + 3;
            while (terminator_end < text.size()) {
                if (is_cjk_terminator(text, terminator_end)) {
                    terminator_end += 3;
                } else if (text[terminator_end] == '.' || text[terminator_end] == '!' ||
                           text[terminator_end] == '?') {
                    ++terminator_end;
                } else {
                    break;
                }
            }
            const std::size_t end = consume_closing_punctuation(text, terminator_end);
            if (end == text.size()) {
                break;
            }
            boundaries.push_back(end);
            i = end;
            continue;
        }

        const char ch = text[i];
        if (ch == '.' || ch == '!' || ch == '?') {
            std::size_t terminator_end = i + 1;
            while (terminator_end < text.size() &&
                   (text[terminator_end] == '.' || text[terminator_end] == '!' ||
                    text[terminator_end] == '?')) {
                ++terminator_end;
            }
            const std::size_t terminator_len = terminator_end - i;
            const std::size_t end = consume_closing_punctuation(text, terminator_end);

            if (end < text.size() && is_ascii_space(text[end])) {
                const bool single_dot = (ch == '.' && terminator_len == 1);
                if (single_dot && is_common_abbreviation(text, i)) {
                    i = end;
                    continue;
                }
                bool all_dots = (ch == '.' && terminator_len >= 2);
                for (std::size_t k = i + 1; all_dots && k < terminator_end; ++k) {
                    if (text[k] != '.') {
                        all_dots = false;
                    }
                }
                const bool is_ellipsis = all_dots;
                if (is_ellipsis) {
                    std::size_t next_non_space = end;
                    while (next_non_space < text.size() && is_ascii_space(text[next_non_space])) {
                        ++next_non_space;
                    }
                    if (next_non_space == text.size()) {
                        break;
                    }
                    if (is_unicode_lowercase_letter(decode_utf8_at(text, next_non_space))) {
                        i = end;
                        continue;
                    }
                }
                boundaries.push_back(end);
                i = end;
                continue;
            }
            i = end;
            continue;
        }

        ++i;
    }
    return boundaries;
}

}  // namespace breezly
