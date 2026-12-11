#include "breezly_translate/text/placeholder_protection.hpp"

#include <cctype>
#include <string>
#include <utility>

#include "breezly_translate/text/utf8.hpp"

namespace breezly_translate {
namespace {

bool is_ascii_alpha(char c) noexcept {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

bool is_ascii_digit(char c) noexcept {
    return c >= '0' && c <= '9';
}

bool is_ident_char(char c) noexcept {
    return is_ascii_alpha(c) || is_ascii_digit(c) || c == '_';
}

// Matches structured game/system identifiers like NPC_001, ITEM_12, quest_id_01.
bool matches_identifier(std::string_view text, std::size_t pos, std::size_t& out_len) noexcept {
    if (pos > 0 && is_ident_char(text[pos - 1])) {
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
    if (end < text.size() && is_ident_char(text[end])) {
        return false;
    }
    if (has_underscore && has_digit) {
        out_len = end - pos;
        return true;
    }
    return false;
}

// Matches {var_name} or {var:fmt} without nested braces or whitespace.
bool matches_braced_variable(std::string_view text, std::size_t pos,
                             std::size_t& out_len) noexcept {
    if (text[pos] != '{') {
        return false;
    }
    std::size_t end = pos + 1;
    if (end >= text.size() || !(is_ascii_alpha(text[end]) || text[end] == '_')) {
        return false;
    }
    while (end < text.size() && text[end] != '}') {
        const char c = text[end];
        if (c == '{' || c == ' ' || c == '\t' || c == '\n' || c == '\r') {
            return false;
        }
        ++end;
    }
    if (end < text.size() && text[end] == '}') {
        out_len = end + 1 - pos;
        return true;
    }
    return false;
}

// Matches http:// or https:// URLs up to whitespace or closing delimiter.
bool matches_url(std::string_view text, std::size_t pos, std::size_t& out_len) noexcept {
    constexpr std::string_view kHttp = "http://";
    constexpr std::string_view kHttps = "https://";
    std::size_t prefix_len = 0;
    if (text.substr(pos).starts_with(kHttps)) {
        prefix_len = kHttps.size();
    } else if (text.substr(pos).starts_with(kHttp)) {
        prefix_len = kHttp.size();
    } else {
        return false;
    }
    std::size_t end = pos + prefix_len;
    if (end >= text.size() || text[end] == ' ' || text[end] == '\t' || text[end] == '\n' ||
        text[end] == '\r') {
        return false;
    }
    while (end < text.size()) {
        const char c = text[end];
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '"' || c == '\'' || c == '<' ||
            c == '>') {
            break;
        }
        ++end;
    }
    while (end > pos + prefix_len &&
           (text[end - 1] == '.' || text[end - 1] == ',' || text[end - 1] == ')' ||
            text[end - 1] == ']' || text[end - 1] == ';' || text[end - 1] == ':')) {
        --end;
    }
    out_len = end - pos;
    return out_len > prefix_len;
}

// Matches single HTML/XML tags like <br>, <br/>, <span class="a">, </span>.
bool matches_html_tag(std::string_view text, std::size_t pos, std::size_t& out_len) noexcept {
    if (text[pos] != '<') {
        return false;
    }
    std::size_t end = pos + 1;
    if (end >= text.size()) {
        return false;
    }
    if (text[end] == '/') {
        ++end;
    }
    if (end >= text.size() || !is_ascii_alpha(text[end])) {
        return false;
    }
    while (end < text.size() && text[end] != '>') {
        if (text[end] == '\n' || text[end] == '\r' || text[end] == '<') {
            return false;
        }
        ++end;
    }
    if (end < text.size() && text[end] == '>') {
        out_len = end + 1 - pos;
        return true;
    }
    return false;
}

// Matches single-line inline code spans like `symbol_name`.
bool matches_inline_code(std::string_view text, std::size_t pos, std::size_t& out_len) noexcept {
    if (text[pos] != '`') {
        return false;
    }
    std::size_t end = pos + 1;
    while (end < text.size() && text[end] != '`') {
        if (text[end] == '\n' || text[end] == '\r') {
            return false;
        }
        ++end;
    }
    if (end < text.size() && text[end] == '`') {
        out_len = end + 1 - pos;
        return true;
    }
    return false;
}

std::string make_token(std::size_t index) {
    return "__BREEZLY_PH_" + std::to_string(index) + "__";
}

}  // namespace

PlaceholderProtector::PlaceholderProtector(PlaceholderProtectionOptions options)
    : options_(std::move(options)) {}

Result<ProtectedText> PlaceholderProtector::protect(std::string_view text) const {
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

    std::string out;
    out.reserve(text.size());
    std::vector<ProtectedSpan> spans;
    std::size_t next_id = 0;

    const auto emit_span = [&](std::string_view original, PlaceholderKind kind) {
        std::string token;
        do {
            token = make_token(next_id++);
        } while (text.find(token) != std::string_view::npos);
        out.append(token);
        spans.push_back(ProtectedSpan{std::move(token), std::string(original), kind});
    };

    std::size_t i = 0;
    while (i < text.size()) {
        bool matched = false;

        // Custom literals take highest priority
        for (const auto& lit : options_.custom_literals) {
            if (i + lit.size() <= text.size() && text.substr(i, lit.size()) == lit) {
                emit_span(lit, PlaceholderKind::identifier);
                i += lit.size();
                matched = true;
                break;
            }
        }
        if (matched) {
            continue;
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

    std::string result(translated_text);
    for (const auto& span : spans) {
        std::size_t first_pos = result.find(span.token);
        if (first_pos == std::string::npos) {
            return TranslationError{TranslationErrorCode::placeholder_corrupted,
                                    "Protected placeholder missing from translated output",
                                    {}};
        }
        std::size_t second_pos = result.find(span.token, first_pos + span.token.size());
        if (second_pos != std::string::npos) {
            return TranslationError{TranslationErrorCode::placeholder_corrupted,
                                    "Protected placeholder duplicated in translated output",
                                    {}};
        }
        result.replace(first_pos, span.token.size(), span.original);
    }
    return result;
}

}  // namespace breezly_translate
