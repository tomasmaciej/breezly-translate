#include "breezly/text/sentence_segmenter.hpp"

#include <array>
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

// Consumes ASCII and common UTF-8 closing quotes/brackets at text[pos..], returning new offset.
std::size_t consume_closing_punctuation(std::string_view text, std::size_t pos) noexcept {
    while (pos < text.size()) {
        const char c = text[pos];
        if (c == '"' || c == '\'' || c == ')' || c == ']' || c == '}') {
            ++pos;
            continue;
        }
        if (pos + 3 <= text.size()) {
            const std::string_view seq = text.substr(pos, 3);
            // U+201D '”', U+2019 '’', U+300D '」', U+300F '』', U+FF09 '）', U+3011 '】'
            if (seq == "\xE2\x80\x9D" || seq == "\xE2\x80\x99" || seq == "\xE3\x80\x8D" ||
                seq == "\xE3\x80\x8F" || seq == "\xEF\xBC\x89" || seq == "\xE3\x80\x91") {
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
            const std::size_t end = consume_closing_punctuation(text, i + 3);
            boundaries.push_back(end);
            i = end;
            continue;
        }

        // ASCII sentence-ending punctuation: '.', '!', '?'
        const char ch = text[i];
        if (ch == '.' || ch == '!' || ch == '?') {
            std::size_t terminator_end = i + 1;
            while (terminator_end < text.size() &&
                   (text[terminator_end] == '.' || text[terminator_end] == '!' ||
                    text[terminator_end] == '?')) {
                ++terminator_end;
            }
            // Compute single_dot and is_ellipsis BEFORE consuming closing quotes/brackets so
            // `He said "Hi." next` is not misclassified as an ellipsis and `(etc.)` stays intact.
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
                    // Wait until a non-space character arrives so streaming invariance holds
                    // across `"Wait... "` + `"really?"`.
                    if (next_non_space == text.size()) {
                        break;
                    }
                    if (text[next_non_space] >= 'a' && text[next_non_space] <= 'z') {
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
