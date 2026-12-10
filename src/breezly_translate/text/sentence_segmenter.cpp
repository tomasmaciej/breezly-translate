#include "breezly_translate/text/sentence_segmenter.hpp"

#include <array>
#include <string>

namespace breezly_translate {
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

bool is_closing_punctuation(char c) noexcept {
    return c == '"' || c == '\'' || c == ')' || c == ']' || c == '}';
}

bool is_cjk_terminator(std::string_view text, std::size_t pos) noexcept {
    if (pos + 3 > text.size()) {
        return false;
    }
    const std::string_view seq = text.substr(pos, 3);
    // U+3002 '。', U+FF01 '！', U+FF1F '？'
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
        // Paragraph break: \n\n or \r\n\r\n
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

        // CJK sentence-ending punctuation (3-byte UTF-8)
        if (is_cjk_terminator(text, i)) {
            std::size_t end = i + 3;
            while (end < text.size() && is_closing_punctuation(text[end])) {
                ++end;
            }
            boundaries.push_back(end);
            i = end;
            continue;
        }

        // ASCII sentence-ending punctuation: '.', '!', '?'
        const char ch = text[i];
        if (ch == '.' || ch == '!' || ch == '?') {
            std::size_t end = i + 1;
            // Consume repeated terminators (e.g. "...", "?!", "!!")
            while (end < text.size() &&
                   (text[end] == '.' || text[end] == '!' || text[end] == '?')) {
                ++end;
            }
            // Consume optional closing quotes/brackets
            while (end < text.size() && is_closing_punctuation(text[end])) {
                ++end;
            }
            // Require following whitespace so streaming doesn't split decimals ("3.14")
            // or incomplete ellipses ("...").
            if (end < text.size() && is_ascii_space(text[end])) {
                const bool single_dot = (ch == '.' && end == i + 1);
                if (single_dot && is_common_abbreviation(text, i)) {
                    i = end;
                    continue;
                }
                // Do not split mid-sentence ellipsis followed by lowercase letter (e.g. "Wait...
                // really?").
                const bool is_ellipsis = (ch == '.' && end - i >= 2);
                if (is_ellipsis) {
                    std::size_t next_non_space = end;
                    while (next_non_space < text.size() && is_ascii_space(text[next_non_space])) {
                        ++next_non_space;
                    }
                    if (next_non_space < text.size() && text[next_non_space] >= 'a' &&
                        text[next_non_space] <= 'z') {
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

}  // namespace breezly_translate
