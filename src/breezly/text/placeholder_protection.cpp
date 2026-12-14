#include "breezly/text/placeholder_protection.hpp"

#include <algorithm>
#include <array>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>

#include "breezly/text/utf8.hpp"

namespace breezly {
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

bool is_ascii_space(char c) noexcept {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r';
}

char to_ascii_lower(char c) noexcept {
    return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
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
    std::size_t end = pos + 1;
    if (end >= text.size() || !(is_ascii_alpha(text[end]) || text[end] == '_')) {
        return false;
    }
    while (end < text.size() && text[end] != '}') {
        const char c = text[end];
        if (c == '{' || is_ascii_space(c)) {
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
    if (end >= text.size() || is_ascii_space(text[end])) {
        return false;
    }
    int open_parens = 0;
    while (end < text.size()) {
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
        }
        ++end;
    }
    while (end > pos + prefix_len) {
        const char last = text[end - 1];
        if (last == '.' || last == ',' || last == '!' || last == '?' || last == ']' ||
            last == ';' || last == ':') {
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
    std::size_t end = pos + 1;
    if (end >= text.size()) {
        return false;
    }
    const bool is_closing = (text[end] == '/');
    if (is_closing) {
        ++end;
    }
    if (end >= text.size() || !is_ascii_alpha(text[end])) {
        return false;
    }
    while (end < text.size() && (is_ascii_alpha(text[end]) || is_ascii_digit(text[end]) ||
                                 text[end] == '-' || text[end] == '_' || text[end] == ':')) {
        ++end;
    }
    if (end >= text.size()) {
        return false;
    }
    if (is_closing) {
        while (end < text.size() && (text[end] == ' ' || text[end] == '\t')) {
            ++end;
        }
        if (end < text.size() && text[end] == '>') {
            out_len = end + 1 - pos;
            return true;
        }
        return false;
    }

    if (text[end] == '>') {
        out_len = end + 1 - pos;
        return true;
    }
    if (text[end] == '/' && end + 1 < text.size() && text[end + 1] == '>') {
        out_len = end + 2 - pos;
        return true;
    }
    if (!is_ascii_space(text[end])) {
        return false;
    }

    bool saw_any_attr = false;
    bool all_attrs_valid = true;
    while (end < text.size()) {
        while (end < text.size() && is_ascii_space(text[end])) {
            ++end;
        }
        if (end >= text.size()) {
            return false;
        }
        if (text[end] == '>') {
            if (!saw_any_attr || all_attrs_valid) {
                out_len = end + 1 - pos;
                return true;
            }
            return false;
        }
        if (text[end] == '/' && end + 1 < text.size() && text[end + 1] == '>') {
            if (!saw_any_attr || all_attrs_valid) {
                out_len = end + 2 - pos;
                return true;
            }
            return false;
        }
        if (!is_ascii_alpha(text[end]) && text[end] != '_') {
            return false;
        }
        saw_any_attr = true;
        const std::size_t attr_start = end;
        while (end < text.size() &&
               (is_ascii_alpha(text[end]) || is_ascii_digit(text[end]) || text[end] == '-' ||
                text[end] == '_' || text[end] == ':' || text[end] == '.')) {
            ++end;
        }
        const std::string_view attr_name = text.substr(attr_start, end - attr_start);
        std::size_t ws = end;
        while (ws < text.size() && is_ascii_space(text[ws])) {
            ++ws;
        }
        if (ws < text.size() && text[ws] == '=') {
            end = ws + 1;
            while (end < text.size() && is_ascii_space(text[end])) {
                ++end;
            }
            if (end >= text.size()) {
                return false;
            }
            if (text[end] == '"' || text[end] == '\'') {
                const char quote = text[end++];
                while (end < text.size() && text[end] != quote) {
                    ++end;
                }
                if (end >= text.size() || text[end] != quote) {
                    return false;
                }
                ++end;
            } else {
                const std::size_t val_start = end;
                while (end < text.size() && !is_ascii_space(text[end]) && text[end] != '>' &&
                       text[end] != '<' && text[end] != '"' && text[end] != '\'') {
                    ++end;
                }
                if (end == val_start) {
                    return false;
                }
            }
        } else if (!is_known_html_boolean_attr(attr_name)) {
            all_attrs_valid = false;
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
    return "__BREEZLY_PH_" + std::to_string(index) + "__";
}

}  // namespace

PlaceholderProtector::PlaceholderProtector(PlaceholderProtectionOptions options)
    : options_(std::move(options)) {
    std::sort(options_.custom_literals.begin(), options_.custom_literals.end(),
              [](const std::string& a, const std::string& b) {
                  if (a.size() != b.size()) {
                      return a.size() > b.size();
                  }
                  return a < b;
              });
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

    const auto token_collides = [&](std::string_view token) -> bool {
        if (text.find(token) != std::string_view::npos) {
            return true;
        }
        for (const auto& lit : options_.custom_literals) {
            if (lit.find(token) != std::string_view::npos) {
                return true;
            }
        }
        for (std::string_view avoid : avoid_substrings) {
            if (avoid.find(token) != std::string_view::npos) {
                return true;
            }
        }
        return false;
    };

    std::string out;
    out.reserve(text.size());
    std::vector<ProtectedSpan> spans;
    std::size_t next_id = 0;

    const auto emit_span = [&](std::string_view original, PlaceholderKind kind) {
        std::string token;
        do {
            token = make_token(next_id++);
        } while (token_collides(token));
        out.append(token);
        spans.push_back(ProtectedSpan{std::move(token), std::string(original), kind});
    };

    std::size_t i = 0;
    while (i < text.size()) {
        bool matched = false;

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

    std::unordered_map<std::string_view, std::string_view> lookup;
    lookup.reserve(spans.size());
    for (const auto& span : spans) {
        lookup.emplace(span.token, span.original);
    }

    constexpr std::string_view kPrefix = "__BREEZLY_PH_";
    constexpr std::string_view kSuffix = "__";

    std::string result;
    result.reserve(translated_text.size());
    std::unordered_set<std::string_view> seen_tokens;
    seen_tokens.reserve(spans.size());

    std::size_t pos = 0;
    while (pos < translated_text.size()) {
        const std::size_t hit = translated_text.find(kPrefix, pos);
        if (hit == std::string_view::npos) {
            result.append(translated_text.substr(pos));
            break;
        }
        result.append(translated_text.substr(pos, hit - pos));

        const std::size_t num_start = hit + kPrefix.size();
        std::size_t num_end = num_start;
        while (num_end < translated_text.size() && translated_text[num_end] >= '0' &&
               translated_text[num_end] <= '9') {
            ++num_end;
        }
        if (num_end > num_start && translated_text.substr(num_end).starts_with(kSuffix)) {
            const std::size_t token_end = num_end + kSuffix.size();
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
