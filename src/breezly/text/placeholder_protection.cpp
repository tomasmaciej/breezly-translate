#include "breezly/text/placeholder_protection.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>

#include "breezly/text/utf8.hpp"

namespace breezly {
namespace {

constexpr std::string_view kPhPrefix = "__BREEZLY_PH_";
constexpr std::string_view kPhSuffix = "__";
constexpr std::size_t kMaxHtmlTagBytes = 2048;

bool is_ascii_alpha(char c) noexcept {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

bool is_ascii_digit(char c) noexcept {
    return c >= '0' && c <= '9';
}

bool is_ident_char(char c) noexcept {
    return is_ascii_alpha(c) || is_ascii_digit(c) || c == '_';
}

bool is_ascii_space(char c) noexcept {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r';
}

char to_ascii_lower(char c) noexcept {
    return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
}

std::uint32_t decode_utf8_prev(std::string_view text, std::size_t end) noexcept {
    if (end == 0 || end > text.size()) {
        return 0;
    }
    std::size_t pos = end - 1;
    while (pos > 0 && (static_cast<unsigned char>(text[pos]) & 0xC0) == 0x80) {
        --pos;
    }
    const auto b0 = static_cast<unsigned char>(text[pos]);
    if (b0 < 0x80) {
        return b0;
    }
    if ((b0 & 0xE0) == 0xC0 && pos + 2 <= end) {
        const auto b1 = static_cast<unsigned char>(text[pos + 1]);
        return ((b0 & 0x1FU) << 6) | (b1 & 0x3FU);
    }
    if ((b0 & 0xF0) == 0xE0 && pos + 3 <= end) {
        const auto b1 = static_cast<unsigned char>(text[pos + 1]);
        const auto b2 = static_cast<unsigned char>(text[pos + 2]);
        return ((b0 & 0x0FU) << 12) | ((b1 & 0x3FU) << 6) | (b2 & 0x3FU);
    }
    if ((b0 & 0xF8) == 0xF0 && pos + 4 <= end) {
        const auto b1 = static_cast<unsigned char>(text[pos + 1]);
        const auto b2 = static_cast<unsigned char>(text[pos + 2]);
        const auto b3 = static_cast<unsigned char>(text[pos + 3]);
        return ((b0 & 0x07U) << 18) | ((b1 & 0x3FU) << 12) | ((b2 & 0x3FU) << 6) | (b3 & 0x3FU);
    }
    return 0xFFFD;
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

bool is_unicode_word_codepoint(std::uint32_t cp) noexcept {
    if (cp < 0x80) {
        return is_ident_char(static_cast<char>(cp));
    }
    if (cp >= 0x00C0 && cp <= 0x024F && cp != 0x00D7 && cp != 0x00F7) {
        return true;
    }
    if ((cp >= 0x0300 && cp <= 0x036F) || (cp >= 0x1AB0 && cp <= 0x1AFF) ||
        (cp >= 0x1DC0 && cp <= 0x1DFF) || (cp >= 0x20D0 && cp <= 0x20FF) ||
        (cp >= 0xFE20 && cp <= 0xFE2F)) {
        return true;
    }
    if (cp >= 0x0370 && cp <= 0x03FF) {
        return cp != 0x0374 && cp != 0x0375 && cp != 0x037E && cp != 0x0384 && cp != 0x0385 &&
               cp != 0x0387 && cp != 0x03F6;
    }
    if (cp >= 0x0400 && cp <= 0x04FF) {
        return cp != 0x0482 && cp != 0x0488 && cp != 0x0489;
    }
    // Hebrew letters and marks (excluding maqaf, paseq, sof pasuq, nun hafukha, geresh/gershayim).
    if (cp >= 0x0591 && cp <= 0x05F2) {
        return cp != 0x05BE && cp != 0x05C0 && cp != 0x05C3 && cp != 0x05C6;
    }
    // Arabic letters, diacritics, and digits (excluding Arabic punctuation ، ؛ ؟ ٪..٭ ۔).
    if ((cp >= 0x0620 && cp <= 0x0669) || (cp >= 0x066E && cp <= 0x06D3) || cp == 0x06D5 ||
        (cp >= 0x06D6 && cp <= 0x06DC) || (cp >= 0x06DF && cp <= 0x06E8) ||
        (cp >= 0x06EA && cp <= 0x06FC) || cp == 0x06FF || (cp >= 0x0750 && cp <= 0x077F)) {
        return true;
    }
    // Devanagari letters, combining marks, and digits (excluding danda/abbreviation punctuation).
    if (cp >= 0x0900 && cp <= 0x097F && cp != 0x0964 && cp != 0x0965 && cp != 0x0970) {
        return true;
    }
    if (cp >= 0x1E00 && cp <= 0x1EFF) {
        return true;
    }
    if ((cp >= 0x1100 && cp <= 0x11FF) || (cp >= 0x3130 && cp <= 0x318F) ||
        (cp >= 0xAC00 && cp <= 0xD7AF)) {
        return true;
    }
    return false;
}

bool starts_with_ascii_ci(std::string_view text, std::size_t pos,
                          std::string_view lower_prefix) noexcept {
    if (pos + lower_prefix.size() > text.size()) {
        return false;
    }
    for (std::size_t i = 0; i < lower_prefix.size(); ++i) {
        if (to_ascii_lower(text[pos + i]) != lower_prefix[i]) {
            return false;
        }
    }
    return true;
}

bool is_known_html_boolean_attr(std::string_view attr) noexcept {
    static constexpr std::array<std::string_view, 24> kBooleanAttrs = {
        "async",       "autofocus", "autoplay", "checked",  "controls",   "defer",
        "disabled",    "download",  "hidden",   "inert",    "ismap",      "itemscope",
        "loop",        "multiple",  "muted",    "nomodule", "novalidate", "open",
        "playsinline", "readonly",  "required", "reversed", "scoped",     "selected",
    };
    if (attr.empty() || attr.size() > 16) {
        return false;
    }
    for (std::string_view known : kBooleanAttrs) {
        if (known.size() != attr.size()) {
            continue;
        }
        bool equal = true;
        for (std::size_t i = 0; i < attr.size(); ++i) {
            if (to_ascii_lower(attr[i]) != known[i]) {
                equal = false;
                break;
            }
        }
        if (equal) {
            return true;
        }
    }
    return false;
}

bool matches_identifier(std::string_view text, std::size_t pos, std::size_t& out_len) noexcept {
    if (pos > 0 && is_unicode_word_codepoint(decode_utf8_prev(text, pos))) {
        return false;
    }
    if (!is_ascii_alpha(text[pos])) {
        return false;
    }
    std::size_t end = pos + 1;
    bool has_underscore = false;
    bool has_digit = false;
    while (end < text.size() && is_ident_char(text[end])) {
        if (text[end] == '_') {
            has_underscore = true;
        } else if (is_ascii_digit(text[end])) {
            has_digit = true;
        }
        ++end;
    }
    if (end < text.size() && is_unicode_word_codepoint(decode_utf8_at(text, end))) {
        return false;
    }
    if (has_underscore && has_digit) {
        out_len = end - pos;
        return true;
    }
    return false;
}

bool matches_braced_variable(std::string_view text, std::size_t pos,
                             std::size_t& out_len) noexcept {
    if (text[pos] != '{') {
        return false;
    }
    // Do not match an inner '{' of an unclosed '{{bad}' or triple '{{{' sequence.
    if (pos > 0 && text[pos - 1] == '{') {
        return false;
    }
    // Support both single-braced ({hero}, {0}, {count:d}) and double-braced ({{count}}, {{0}}).
    const bool is_double = (pos + 1 < text.size() && text[pos + 1] == '{');
    std::size_t end = pos + (is_double ? 2 : 1);
    if (end >= text.size() ||
        !(is_ascii_alpha(text[end]) || is_ascii_digit(text[end]) || text[end] == '_')) {
        return false;
    }
    while (end < text.size() && text[end] != '}') {
        const char c = text[end];
        if (c == '{' || is_ascii_space(c)) {
            return false;
        }
        ++end;
    }
    if (is_double) {
        if (end + 1 < text.size() && text[end] == '}' && text[end + 1] == '}') {
            if (end + 2 < text.size() && text[end + 2] == '}') {
                return false;
            }
            out_len = end + 2 - pos;
            return true;
        }
        return false;
    }
    if (end < text.size() && text[end] == '}') {
        if (end + 1 < text.size() && text[end + 1] == '}') {
            return false;
        }
        out_len = end + 1 - pos;
        return true;
    }
    return false;
}

bool is_printf_conversion(char c) noexcept {
    switch (c) {
        case 'd':
        case 'i':
        case 'u':
        case 'o':
        case 'x':
        case 'X':
        case 'f':
        case 'F':
        case 'e':
        case 'E':
        case 'g':
        case 'G':
        case 'a':
        case 'A':
        case 'c':
        case 's':
        case 'p':
        case '@':
            return true;
        default:
            return false;
    }
}

bool matches_printf_token(std::string_view text, std::size_t pos, std::size_t& out_len) noexcept {
    if (text[pos] != '%') {
        return false;
    }
    // Count preceding '%' characters: an odd count means this '%' is the second half of an
    // escaped "%%", whereas an even count (0, 2, ...) allows matching e.g. "%%%s".
    if (pos > 0) {
        std::size_t prev_percents = 0;
        std::size_t k = pos;
        while (k > 0 && text[k - 1] == '%') {
            ++prev_percents;
            --k;
        }
        if ((prev_percents % 2) == 1) {
            return false;
        }
        if (prev_percents == 0) {
            const std::uint32_t prev_cp = decode_utf8_prev(text, pos);
            if (prev_cp != '_' && is_unicode_word_codepoint(prev_cp)) {
                return false;
            }
        }
    }
    std::size_t end = pos + 1;
    if (end >= text.size()) {
        return false;
    }
    // Optional POSIX positional argument index: [1-9][0-9]*$
    if (text[end] >= '1' && text[end] <= '9') {
        std::size_t p = end + 1;
        while (p < text.size() && is_ascii_digit(text[p])) {
            ++p;
        }
        if (p < text.size() && text[p] == '$') {
            end = p + 1;
        }
    }
    // Optional flags (intentionally excluding ' ' to avoid false positives like "50% discount").
    while (end < text.size() &&
           (text[end] == '-' || text[end] == '+' || text[end] == '#' || text[end] == '0')) {
        ++end;
    }
    // Optional minimum field width.
    if (end < text.size() && text[end] == '*') {
        ++end;
    } else {
        while (end < text.size() && is_ascii_digit(text[end])) {
            ++end;
        }
    }
    // Optional precision: .([0-9]*|\*)
    if (end < text.size() && text[end] == '.') {
        ++end;
        if (end < text.size() && text[end] == '*') {
            ++end;
        } else {
            while (end < text.size() && is_ascii_digit(text[end])) {
                ++end;
            }
        }
    }
    // Optional length modifier.
    if (end < text.size()) {
        const char lc = text[end];
        if (lc == 'h' || lc == 'l') {
            ++end;
            if (end < text.size() && text[end] == lc) {
                ++end;
            }
        } else if (lc == 'j' || lc == 'z' || lc == 't' || lc == 'L') {
            ++end;
        }
    }
    if (end >= text.size() || !is_printf_conversion(text[end])) {
        return false;
    }
    ++end;
    // Right boundary: must not be glued to a Unicode word char (e.g. "%score", "%są").
    if (end < text.size() && is_unicode_word_codepoint(decode_utf8_at(text, end))) {
        return false;
    }
    out_len = end - pos;
    return true;
}

bool is_url_unicode_delimiter(std::uint32_t cp) noexcept {
    // Unicode whitespace (NBSP, EN/EM/IDEOGRAPHIC space, ZWSP, BOM, line/paragraph separators).
    if (cp == 0x00A0 || cp == 0x1680 || (cp >= 0x2000 && cp <= 0x200B) || cp == 0x2028 ||
        cp == 0x2029 || cp == 0x202F || cp == 0x205F || cp == 0x3000 || cp == 0xFEFF) {
        return true;
    }
    // Guillemets and Unicode quotation marks.
    if (cp == 0x00AB || cp == 0x00BB || (cp >= 0x2018 && cp <= 0x201F)) {
        return true;
    }
    // CJK symbols/punctuation (、 。 「 」 《 》 etc.), fullwidth punctuation, and CJK/Kana/Hangul
    // scripts (so space-free CJK prose directly following a URL is never swallowed into the URL).
    if ((cp >= 0x3001 && cp <= 0x30FF) || (cp >= 0x3130 && cp <= 0x318F) ||
        (cp >= 0x31F0 && cp <= 0x31FF) || (cp >= 0x3400 && cp <= 0x4DBF) ||
        (cp >= 0x4E00 && cp <= 0x9FFF) || (cp >= 0xAC00 && cp <= 0xD7AF) ||
        (cp >= 0x1100 && cp <= 0x11FF) || (cp >= 0xF900 && cp <= 0xFAFF) ||
        (cp >= 0xFF01 && cp <= 0xFF9D) || (cp >= 0x20000 && cp <= 0x2FA1F)) {
        return true;
    }
    return false;
}

std::size_t utf8_char_len(std::string_view text, std::size_t pos) noexcept {
    if (pos >= text.size()) {
        return 0;
    }
    const auto b0 = static_cast<unsigned char>(text[pos]);
    if (b0 < 0x80) {
        return 1;
    }
    if ((b0 & 0xE0) == 0xC0 && pos + 2 <= text.size()) {
        return 2;
    }
    if ((b0 & 0xF0) == 0xE0 && pos + 3 <= text.size()) {
        return 3;
    }
    if ((b0 & 0xF8) == 0xF0 && pos + 4 <= text.size()) {
        return 4;
    }
    return 1;
}

bool matches_url(std::string_view text, std::size_t pos, std::size_t& out_len) noexcept {
    if (pos > 0 && is_unicode_word_codepoint(decode_utf8_prev(text, pos))) {
        return false;
    }
    std::size_t prefix_len = 0;
    if (starts_with_ascii_ci(text, pos, "https://")) {
        prefix_len = 8;
    } else if (starts_with_ascii_ci(text, pos, "http://")) {
        prefix_len = 7;
    } else {
        return false;
    }
    std::size_t end = pos + prefix_len;
    if (end >= text.size() || is_ascii_space(text[end])) {
        return false;
    }
    int open_parens = 0;
    int open_braces = 0;
    int open_brackets = 0;
    while (end < text.size()) {
        const auto b0 = static_cast<unsigned char>(text[end]);
        if (b0 < 0x80) {
            const char c = text[end];
            if (is_ascii_space(c) || c == '"' || c == '\'' || c == '<' || c == '>') {
                break;
            }
            if (c == '(') {
                ++open_parens;
            } else if (c == ')') {
                if (open_parens == 0) {
                    break;
                }
                --open_parens;
            } else if (c == '{') {
                ++open_braces;
            } else if (c == '}') {
                if (open_braces == 0) {
                    break;
                }
                --open_braces;
            } else if (c == '[') {
                ++open_brackets;
            } else if (c == ']') {
                if (open_brackets == 0) {
                    break;
                }
                --open_brackets;
            }
            ++end;
        } else {
            const std::uint32_t cp = decode_utf8_at(text, end);
            if (is_url_unicode_delimiter(cp)) {
                break;
            }
            end += utf8_char_len(text, end);
        }
    }
    while (end > pos + prefix_len) {
        const char last = text[end - 1];
        if (last == '.' || last == ',' || last == '!' || last == '?' || last == ';' ||
            last == ':') {
            --end;
        } else {
            break;
        }
    }
    out_len = end - pos;
    return out_len > prefix_len;
}

bool matches_html_tag(std::string_view text, std::size_t pos, std::size_t& out_len) noexcept {
    if (text[pos] != '<') {
        return false;
    }
    // Cap scan length per candidate '<' to guarantee linear worst-case complexity on untrusted
    // inputs containing unclosed quotes or adversarial tag prefixes.
    const std::size_t max_end = std::min(text.size(), pos + kMaxHtmlTagBytes);
    std::size_t end = pos + 1;
    if (end >= max_end) {
        return false;
    }
    const bool is_closing = (text[end] == '/');
    if (is_closing) {
        ++end;
    }
    if (end >= max_end || !is_ascii_alpha(text[end])) {
        return false;
    }
    while (end < max_end && (is_ascii_alpha(text[end]) || is_ascii_digit(text[end]) ||
                             text[end] == '-' || text[end] == '_' || text[end] == ':')) {
        ++end;
    }
    if (end >= max_end) {
        return false;
    }
    if (is_closing) {
        while (end < max_end && (text[end] == ' ' || text[end] == '\t')) {
            ++end;
        }
        if (end < max_end && text[end] == '>') {
            out_len = end + 1 - pos;
            return true;
        }
        return false;
    }

    if (text[end] == '>') {
        out_len = end + 1 - pos;
        return true;
    }
    if (text[end] == '/' && end + 1 < max_end && text[end + 1] == '>') {
        out_len = end + 2 - pos;
        return true;
    }
    if (!is_ascii_space(text[end])) {
        return false;
    }

    while (end < max_end) {
        while (end < max_end && is_ascii_space(text[end])) {
            ++end;
        }
        if (end >= max_end) {
            return false;
        }
        if (text[end] == '>') {
            out_len = end + 1 - pos;
            return true;
        }
        if (text[end] == '/' && end + 1 < max_end && text[end + 1] == '>') {
            out_len = end + 2 - pos;
            return true;
        }
        if (!is_ascii_alpha(text[end]) && text[end] != '_') {
            return false;
        }
        const std::size_t attr_start = end;
        while (end < max_end &&
               (is_ascii_alpha(text[end]) || is_ascii_digit(text[end]) || text[end] == '-' ||
                text[end] == '_' || text[end] == ':' || text[end] == '.')) {
            ++end;
        }
        const std::string_view attr_name = text.substr(attr_start, end - attr_start);
        std::size_t ws = end;
        while (ws < max_end && is_ascii_space(text[ws])) {
            ++ws;
        }
        if (ws < max_end && text[ws] == '=') {
            end = ws + 1;
            while (end < max_end && is_ascii_space(text[end])) {
                ++end;
            }
            if (end >= max_end) {
                return false;
            }
            if (text[end] == '"' || text[end] == '\'') {
                const char quote = text[end++];
                while (end < max_end && text[end] != quote) {
                    ++end;
                }
                if (end >= max_end || text[end] != quote) {
                    return false;
                }
                ++end;
            } else {
                const std::size_t val_start = end;
                while (end < max_end && !is_ascii_space(text[end]) && text[end] != '>' &&
                       text[end] != '<' && text[end] != '"' && text[end] != '\'') {
                    ++end;
                }
                if (end == val_start) {
                    return false;
                }
            }
        } else if (!is_known_html_boolean_attr(attr_name)) {
            return false;
        }
    }
    return false;
}

bool matches_inline_code(std::string_view text, std::size_t pos, std::size_t& out_len) noexcept {
    if (text[pos] != '`') {
        return false;
    }
    if (pos > 0 && text[pos - 1] == '`') {
        return false;
    }
    if (pos + 1 < text.size() && text[pos + 1] == '`') {
        return false;
    }
    std::size_t end = pos + 1;
    while (end < text.size() && text[end] != '`') {
        if (text[end] == '\n' || text[end] == '\r') {
            return false;
        }
        ++end;
    }
    if (end > pos + 1 && end < text.size() && text[end] == '`') {
        if (end + 1 < text.size() && text[end + 1] == '`') {
            return false;
        }
        out_len = end + 1 - pos;
        return true;
    }
    return false;
}

std::string make_token(std::size_t index) {
    return std::string(kPhPrefix) + std::to_string(index) + std::string(kPhSuffix);
}

void collect_existing_token_ids(std::string_view sv, std::unordered_set<std::size_t>& used_ids) {
    std::size_t p = 0;
    while ((p = sv.find(kPhPrefix, p)) != std::string_view::npos) {
        const std::size_t num_start = p + kPhPrefix.size();
        std::size_t num_end = num_start;
        while (num_end < sv.size() && is_ascii_digit(sv[num_end])) {
            ++num_end;
        }
        if (num_end > num_start) {
            // Reserve every "<prefix><digits>" regardless of whether "__" follows, so an emitted
            // token immediately after "__BREEZLY_PH_0" or "__BREEZLY_PH_0_" cannot complete a
            // colliding token prefix and corrupt restoration.
            std::size_t id = 0;
            const auto [ptr, ec] = std::from_chars(sv.data() + num_start, sv.data() + num_end, id);
            if (ec == std::errc{} && ptr == sv.data() + num_end) {
                used_ids.insert(id);
            }
            // Resume at num_end so adjacent "__BREEZLY_PH_0__BREEZLY_PH_1__" is still scanned.
            p = num_end;
        } else {
            // Advance by 1 so overlapping "__BREEZLY_PH__BREEZLY_PH_0__" is never skipped.
            p = p + 1;
        }
    }
}

}  // namespace

struct PlaceholderProtector::CustomLiteralTrie {
    struct Node {
        std::size_t first_child = 0;
        std::size_t next_sibling = 0;
        unsigned char byte = 0;
        bool is_terminal = false;
    };

    std::array<std::size_t, 256> root_child_{};
    std::vector<Node> nodes_;
    bool has_any_ = false;

    void build(const std::vector<std::string>& literals) {
        std::size_t total_bytes = 0;
        for (const auto& lit : literals) {
            total_bytes += lit.size();
        }
        if (total_bytes == 0) {
            return;
        }
        nodes_.reserve(std::min<std::size_t>(total_bytes + 1, 65536));
        nodes_.emplace_back();  // Index 0 = dummy root sentinel.
        for (const auto& lit : literals) {
            if (lit.empty()) {
                continue;
            }
            has_any_ = true;
            const auto first_b = static_cast<unsigned char>(lit[0]);
            std::size_t curr = root_child_[first_b];
            if (curr == 0) {
                curr = nodes_.size();
                nodes_.push_back(Node{0, 0, first_b, false});
                root_child_[first_b] = curr;
            }
            for (std::size_t k = 1; k < lit.size(); ++k) {
                const auto b = static_cast<unsigned char>(lit[k]);
                std::size_t child = nodes_[curr].first_child;
                while (child != 0 && nodes_[child].byte != b) {
                    child = nodes_[child].next_sibling;
                }
                if (child == 0) {
                    child = nodes_.size();
                    const std::size_t prev_first = nodes_[curr].first_child;
                    nodes_.push_back(Node{0, prev_first, b, false});
                    nodes_[curr].first_child = child;
                }
                curr = child;
            }
            nodes_[curr].is_terminal = true;
        }
    }

    [[nodiscard]] std::size_t longest_match(std::string_view text, std::size_t pos) const noexcept {
        if (!has_any_ || pos >= text.size()) {
            return 0;
        }
        std::size_t curr = root_child_[static_cast<unsigned char>(text[pos])];
        if (curr == 0) {
            return 0;
        }
        std::size_t best_len = nodes_[curr].is_terminal ? 1 : 0;
        std::size_t scan = pos + 1;
        while (scan < text.size()) {
            const auto b = static_cast<unsigned char>(text[scan]);
            std::size_t child = nodes_[curr].first_child;
            while (child != 0 && nodes_[child].byte != b) {
                child = nodes_[child].next_sibling;
            }
            if (child == 0) {
                break;
            }
            curr = child;
            ++scan;
            if (nodes_[curr].is_terminal) {
                best_len = scan - pos;
            }
        }
        return best_len;
    }
};

PlaceholderProtector::PlaceholderProtector(PlaceholderProtectionOptions options)
    : options_(std::move(options)) {
    std::sort(options_.custom_literals.begin(), options_.custom_literals.end(),
              [](const std::string& a, const std::string& b) {
                  if (a.size() != b.size()) {
                      return a.size() > b.size();
                  }
                  return a < b;
              });
    if (!options_.custom_literals.empty()) {
        auto trie = std::make_shared<CustomLiteralTrie>();
        trie->build(options_.custom_literals);
        if (trie->has_any_) {
            custom_literal_trie_ = std::move(trie);
        }
    }
}

Result<ProtectedText> PlaceholderProtector::protect(std::string_view text) const {
    return protect(text, {});
}

Result<ProtectedText> PlaceholderProtector::protect(
    std::string_view text, const std::vector<std::string_view>& avoid_substrings) const {
    if (!is_valid_utf8(text)) {
        return TranslationError{
            TranslationErrorCode::invalid_utf8, "Input text is not valid UTF-8", {}};
    }
    for (const auto& lit : options_.custom_literals) {
        if (lit.empty()) {
            return TranslationError{TranslationErrorCode::invalid_argument,
                                    "Custom placeholder literal must not be empty",
                                    {}};
        }
        if (!is_valid_utf8(lit)) {
            return TranslationError{TranslationErrorCode::invalid_utf8,
                                    "Custom placeholder literal must be valid UTF-8",
                                    {}};
        }
    }

    // Single-pass O(N) collection of existing __BREEZLY_PH_<id>__ tokens so emit_span() is O(1).
    std::unordered_set<std::size_t> used_token_ids;
    collect_existing_token_ids(text, used_token_ids);
    for (const auto& lit : options_.custom_literals) {
        collect_existing_token_ids(lit, used_token_ids);
    }
    for (std::string_view avoid : avoid_substrings) {
        collect_existing_token_ids(avoid, used_token_ids);
    }

    std::string out;
    out.reserve(text.size());
    std::vector<ProtectedSpan> spans;
    std::size_t next_id = 0;

    const auto emit_span = [&](std::string_view original, PlaceholderKind kind) {
        while (!used_token_ids.empty() && used_token_ids.contains(next_id)) {
            ++next_id;
        }
        std::string token = make_token(next_id++);
        out.append(token);
        spans.push_back(ProtectedSpan{std::move(token), std::string(original), kind});
    };

    std::size_t i = 0;
    while (i < text.size()) {
        if (custom_literal_trie_) {
            const std::size_t lit_len = custom_literal_trie_->longest_match(text, i);
            if (lit_len > 0) {
                emit_span(text.substr(i, lit_len), PlaceholderKind::identifier);
                i += lit_len;
                continue;
            }
        }

        std::size_t len = 0;
        if (options_.protect_inline_code && matches_inline_code(text, i, len)) {
            emit_span(text.substr(i, len), PlaceholderKind::inline_code);
            i += len;
            continue;
        }
        if (options_.protect_urls && matches_url(text, i, len)) {
            emit_span(text.substr(i, len), PlaceholderKind::url);
            i += len;
            continue;
        }
        if (options_.protect_html_tags && matches_html_tag(text, i, len)) {
            emit_span(text.substr(i, len), PlaceholderKind::html_or_xml_tag);
            i += len;
            continue;
        }
        if (options_.protect_braced_variables && matches_braced_variable(text, i, len)) {
            emit_span(text.substr(i, len), PlaceholderKind::braced_variable);
            i += len;
            continue;
        }
        if (options_.protect_printf_tokens && text[i] == '%' && i + 1 < text.size() &&
            text[i + 1] == '%') {
            out.append("%%");
            i += 2;
            continue;
        }
        if (options_.protect_printf_tokens && matches_printf_token(text, i, len)) {
            emit_span(text.substr(i, len), PlaceholderKind::printf_spec);
            i += len;
            continue;
        }
        if (options_.protect_identifiers && matches_identifier(text, i, len)) {
            emit_span(text.substr(i, len), PlaceholderKind::identifier);
            i += len;
            continue;
        }

        out.push_back(text[i]);
        ++i;
    }

    return ProtectedText{std::move(out), std::move(spans)};
}

Result<std::string> PlaceholderProtector::restore(std::string_view translated_text,
                                                  const std::vector<ProtectedSpan>& spans) const {
    if (!is_valid_utf8(translated_text)) {
        return TranslationError{
            TranslationErrorCode::invalid_utf8, "Translated text is not valid UTF-8", {}};
    }
    if (spans.empty()) {
        return std::string(translated_text);
    }

    std::unordered_map<std::string_view, std::string_view> lookup;
    lookup.reserve(spans.size());
    for (const auto& span : spans) {
        lookup.emplace(span.token, span.original);
    }

    std::string result;
    result.reserve(translated_text.size());
    std::unordered_set<std::string_view> seen_tokens;
    seen_tokens.reserve(spans.size());

    std::size_t pos = 0;
    while (pos < translated_text.size()) {
        const std::size_t hit = translated_text.find(kPhPrefix, pos);
        if (hit == std::string_view::npos) {
            result.append(translated_text.substr(pos));
            break;
        }
        result.append(translated_text.substr(pos, hit - pos));

        const std::size_t num_start = hit + kPhPrefix.size();
        std::size_t num_end = num_start;
        while (num_end < translated_text.size() && translated_text[num_end] >= '0' &&
               translated_text[num_end] <= '9') {
            ++num_end;
        }
        if (num_end > num_start && translated_text.substr(num_end).starts_with(kPhSuffix)) {
            const std::size_t token_end = num_end + kPhSuffix.size();
            const std::string_view candidate = translated_text.substr(hit, token_end - hit);
            const auto it = lookup.find(candidate);
            if (it != lookup.end()) {
                if (!seen_tokens.insert(it->first).second) {
                    return TranslationError{TranslationErrorCode::placeholder_corrupted,
                                            "Protected placeholder duplicated in translated output",
                                            {}};
                }
                result.append(it->second);
                pos = token_end;
                continue;
            }
        }

        result.push_back(translated_text[hit]);
        pos = hit + 1;
    }

    if (seen_tokens.size() != spans.size()) {
        return TranslationError{TranslationErrorCode::placeholder_corrupted,
                                "Protected placeholder missing from translated output",
                                {}};
    }
    return result;
}

}  // namespace breezly
