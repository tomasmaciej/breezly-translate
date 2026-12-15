#include "breezly/text/glossary.hpp"

#include <algorithm>
#include <cstdint>
#include <unordered_set>
#include <utility>
#include <vector>

#include "breezly/text/utf8.hpp"

namespace breezly {
namespace {

std::size_t utf8_codepoint_width(std::string_view text, std::size_t idx) noexcept {
    if (idx >= text.size()) {
        return 0;
    }
    const auto b0 = static_cast<unsigned char>(text[idx]);
    std::size_t width = 1;
    if (b0 < 0x80) {
        width = 1;
    } else if ((b0 & 0xE0) == 0xC0) {
        width = 2;
    } else if ((b0 & 0xF0) == 0xE0) {
        width = 3;
    } else if ((b0 & 0xF8) == 0xF0) {
        width = 4;
    } else {
        return 1;
    }
    return (idx + width <= text.size()) ? width : (text.size() - idx);
}

std::uint32_t decode_utf8(std::string_view text, std::size_t& idx) noexcept {
    if (idx >= text.size()) {
        return 0;
    }
    const auto b0 = static_cast<unsigned char>(text[idx]);
    if (b0 < 0x80) {
        ++idx;
        return b0;
    }
    if ((b0 & 0xE0) == 0xC0 && idx + 2 <= text.size()) {
        const auto b1 = static_cast<unsigned char>(text[idx + 1]);
        idx += 2;
        return ((b0 & 0x1FU) << 6) | (b1 & 0x3FU);
    }
    if ((b0 & 0xF0) == 0xE0 && idx + 3 <= text.size()) {
        const auto b1 = static_cast<unsigned char>(text[idx + 1]);
        const auto b2 = static_cast<unsigned char>(text[idx + 2]);
        idx += 3;
        return ((b0 & 0x0FU) << 12) | ((b1 & 0x3FU) << 6) | (b2 & 0x3FU);
    }
    if ((b0 & 0xF8) == 0xF0 && idx + 4 <= text.size()) {
        const auto b1 = static_cast<unsigned char>(text[idx + 1]);
        const auto b2 = static_cast<unsigned char>(text[idx + 2]);
        const auto b3 = static_cast<unsigned char>(text[idx + 3]);
        idx += 4;
        return ((b0 & 0x07U) << 18) | ((b1 & 0x3FU) << 12) | ((b2 & 0x3FU) << 6) | (b3 & 0x3FU);
    }
    ++idx;
    return 0xFFFD;
}

std::uint32_t decode_utf8_prev(std::string_view text, std::size_t end) noexcept {
    if (end == 0 || end > text.size()) {
        return 0;
    }
    std::size_t pos = end - 1;
    while (pos > 0 && (static_cast<unsigned char>(text[pos]) & 0xC0) == 0x80) {
        --pos;
    }
    return decode_utf8(text, pos);
}

void append_utf8(std::string& out, std::uint32_t cp) {
    if (cp < 0x80) {
        out.push_back(static_cast<char>(cp));
    } else if (cp < 0x800) {
        out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp < 0x10000) {
        out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else {
        out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    }
}

std::uint32_t fold_codepoint(std::uint32_t cp) noexcept {
    if (cp >= 'A' && cp <= 'Z') {
        return cp + ('a' - 'A');
    }
    if ((cp >= 0x00C0 && cp <= 0x00D6) || (cp >= 0x00D8 && cp <= 0x00DE)) {
        return cp + 0x20;
    }
    if (cp == 0x0130) {
        return 'i';  // Turkish dotted İ -> i
    }
    if (cp == 0x0178) {
        return 0x00FF;  // Ÿ -> ÿ
    }
    if (cp >= 0x0100 && cp <= 0x017E) {
        if ((cp <= 0x0136 && (cp % 2 == 0)) || (cp >= 0x0139 && cp <= 0x0147 && (cp % 2 == 1)) ||
            (cp >= 0x014A && cp <= 0x0176 && (cp % 2 == 0)) ||
            (cp >= 0x0179 && cp <= 0x017D && (cp % 2 == 1))) {
            return cp + 1;
        }
    }
    if (cp == 0x1E9E) {
        return 0x00DF;  // ẞ -> ß
    }
    if (cp >= 0x0400 && cp <= 0x040F) {
        return cp + 0x50;  // Cyrillic Ѐ-Џ including Ё, Є, І, Ї -> ѐ-џ
    }
    if (cp >= 0x0410 && cp <= 0x042F) {
        return cp + 0x20;  // Cyrillic А-Я -> а-я
    }
    if (cp == 0x0490) {
        return 0x0491;  // Ukrainian Ґ -> ґ
    }
    return cp;
}

std::string normalize_case_utf8(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    std::size_t idx = 0;
    while (idx < text.size()) {
        append_utf8(out, fold_codepoint(decode_utf8(text, idx)));
    }
    return out;
}

bool is_word_codepoint(std::uint32_t cp) noexcept {
    if ((cp >= 'a' && cp <= 'z') || (cp >= 'A' && cp <= 'Z') || (cp >= '0' && cp <= '9') ||
        cp == '_') {
        return true;
    }
    if (cp >= 0x00C0 && cp <= 0x024F && cp != 0x00D7 && cp != 0x00F7) {
        return true;
    }
    if (cp >= 0x0370 && cp <= 0x04FF) {
        return true;
    }
    if (cp >= 0x1E00 && cp <= 0x1EFF) {
        return true;
    }
    return false;
}

// Allocation-free case-insensitive prefix match at UTF-8 lead byte text[pos..].
bool match_case_insensitive_at(std::string_view text, std::size_t pos,
                               std::string_view folded_pattern,
                               std::size_t& out_matched_len) noexcept {
    std::size_t t_idx = pos;
    std::size_t p_idx = 0;
    while (p_idx < folded_pattern.size()) {
        if (t_idx >= text.size()) {
            return false;
        }
        const std::uint32_t t_cp = fold_codepoint(decode_utf8(text, t_idx));
        const std::uint32_t p_cp = decode_utf8(folded_pattern, p_idx);
        if (t_cp != p_cp) {
            return false;
        }
    }
    out_matched_len = t_idx - pos;
    return true;
}

std::string make_glossary_token(std::size_t index) {
    return "__BREEZLY_GLOSSARY_" + std::to_string(index) + "__";
}

}  // namespace

Glossary::Glossary(LanguagePair languages) : languages_(std::move(languages)) {}

std::vector<std::string_view> Glossary::target_terms() const {
    std::vector<std::string_view> terms;
    terms.reserve(rules_.size());
    for (const auto& compiled : rules_) {
        terms.push_back(compiled.rule.target_term);
    }
    return terms;
}

void Glossary::sort_rules() {
    std::sort(rules_.begin(), rules_.end(), [](const CompiledRule& a, const CompiledRule& b) {
        if (a.normalized_source.size() != b.normalized_source.size()) {
            return a.normalized_source.size() > b.normalized_source.size();
        }
        if (a.rule.source_term.size() != b.rule.source_term.size()) {
            return a.rule.source_term.size() > b.rule.source_term.size();
        }
        if (a.rule.case_sensitive != b.rule.case_sensitive) {
            return a.rule.case_sensitive;
        }
        return a.rule.source_term < b.rule.source_term;
    });
}

Result<std::monostate> Glossary::add_rule(std::string_view source_term,
                                          std::string_view target_term, bool case_sensitive,
                                          bool match_whole_word) {
    if (source_term.empty() || target_term.empty()) {
        return TranslationError{TranslationErrorCode::invalid_argument,
                                "Glossary source and target terms must not be empty",
                                {}};
    }
    if (!is_valid_utf8(source_term) || !is_valid_utf8(target_term)) {
        return TranslationError{
            TranslationErrorCode::invalid_utf8, "Glossary terms must be valid UTF-8", {}};
    }

    std::string normalized =
        case_sensitive ? std::string(source_term) : normalize_case_utf8(source_term);

    for (auto& existing : rules_) {
        if (existing.rule.case_sensitive == case_sensitive &&
            existing.normalized_source == normalized) {
            existing.rule.source_term = std::string(source_term);
            existing.rule.target_term = std::string(target_term);
            existing.rule.match_whole_word = match_whole_word;
            sort_rules();
            return std::monostate{};
        }
    }

    rules_.push_back(CompiledRule{
        GlossaryRule{
            std::string(source_term),
            std::string(target_term),
            case_sensitive,
            match_whole_word,
        },
        std::move(normalized),
    });

    sort_rules();
    return std::monostate{};
}

Result<Glossary::MaskedText> Glossary::apply_before_translation(std::string_view text) const {
    return apply_before_translation(text, {});
}

Result<Glossary::MaskedText> Glossary::apply_before_translation(
    std::string_view text, const std::vector<std::string>& skip_tokens) const {
    if (!is_valid_utf8(text)) {
        return TranslationError{
            TranslationErrorCode::invalid_utf8, "Input text is not valid UTF-8", {}};
    }
    if (rules_.empty() || text.empty()) {
        return MaskedText{std::string(text), {}};
    }

    const auto token_collides = [&](std::string_view token) -> bool {
        if (text.find(token) != std::string_view::npos) {
            return true;
        }
        for (const auto& compiled : rules_) {
            if (compiled.rule.target_term.find(token) != std::string_view::npos) {
                return true;
            }
        }
        for (const auto& skip : skip_tokens) {
            if (skip.find(token) != std::string_view::npos) {
                return true;
            }
        }
        return false;
    };

    std::string out;
    out.reserve(text.size());
    std::unordered_map<std::string, std::string> replacements;
    std::size_t next_id = 0;

    const auto starts_with_skip_token = [&](std::size_t pos) noexcept -> bool {
        for (const auto& skip : skip_tokens) {
            if (!skip.empty() && pos + skip.size() <= text.size() &&
                text.substr(pos, skip.size()) == skip) {
                return true;
            }
        }
        return false;
    };

    std::size_t i = 0;
    std::size_t last_skip_end = std::string_view::npos;
    while (i < text.size()) {
        std::size_t best_skip_len = 0;
        for (const auto& skip : skip_tokens) {
            if (skip.size() > best_skip_len && i + skip.size() <= text.size() &&
                text.substr(i, skip.size()) == skip) {
                best_skip_len = skip.size();
            }
        }
        if (best_skip_len > 0) {
            out.append(text.substr(i, best_skip_len));
            i += best_skip_len;
            last_skip_end = i;
            continue;
        }

        bool matched = false;
        for (const CompiledRule& compiled : rules_) {
            std::size_t matched_len = 0;
            if (compiled.rule.case_sensitive) {
                const std::size_t len = compiled.rule.source_term.size();
                if (i + len <= text.size() && text.substr(i, len) == compiled.rule.source_term) {
                    matched_len = len;
                }
            } else {
                match_case_insensitive_at(text, i, compiled.normalized_source, matched_len);
            }

            if (matched_len == 0) {
                continue;
            }
            if (compiled.rule.match_whole_word) {
                // Treat boundaries adjacent to opaque skip_tokens (e.g. HTML tags or placeholders
                // such as __BREEZLY_PH_0__) as word boundaries even though tokens use '_'.
                const bool left_is_skip = (i == last_skip_end);
                if (!left_is_skip && i > 0 && is_word_codepoint(decode_utf8_prev(text, i))) {
                    continue;
                }
                const std::size_t after_pos = i + matched_len;
                if (after_pos < text.size() && !starts_with_skip_token(after_pos)) {
                    std::size_t after = after_pos;
                    if (is_word_codepoint(decode_utf8(text, after))) {
                        continue;
                    }
                }
            }

            std::string token;
            do {
                token = make_glossary_token(next_id++);
            } while (replacements.contains(token) || token_collides(token));

            replacements.emplace(token, compiled.rule.target_term);
            out.append(token);
            i += matched_len;
            matched = true;
            break;
        }
        if (!matched) {
            const std::size_t step = utf8_codepoint_width(text, i);
            out.append(text.substr(i, step));
            i += step;
        }
    }

    return MaskedText{std::move(out), std::move(replacements)};
}

Result<std::string> Glossary::restore_after_translation(
    std::string_view translated_text,
    const std::unordered_map<std::string, std::string>& replacements) const {
    if (!is_valid_utf8(translated_text)) {
        return TranslationError{
            TranslationErrorCode::invalid_utf8, "Translated text is not valid UTF-8", {}};
    }
    if (replacements.empty()) {
        return std::string(translated_text);
    }

    constexpr std::string_view kPrefix = "__BREEZLY_GLOSSARY_";
    constexpr std::string_view kSuffix = "__";

    std::string result;
    result.reserve(translated_text.size());
    std::unordered_set<std::string_view> seen_tokens;
    seen_tokens.reserve(replacements.size());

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
            const auto rep_it = replacements.find(std::string(candidate));
            if (rep_it != replacements.end()) {
                if (!seen_tokens.insert(rep_it->first).second) {
                    return TranslationError{TranslationErrorCode::placeholder_corrupted,
                                            "Duplicate glossary placeholder in translated output",
                                            {}};
                }
                result.append(rep_it->second);
                pos = token_end;
                continue;
            }
        }

        result.push_back(translated_text[hit]);
        pos = hit + 1;
    }

    if (seen_tokens.size() != replacements.size()) {
        return TranslationError{TranslationErrorCode::placeholder_corrupted,
                                "Missing glossary placeholder in translated output",
                                {}};
    }
    return result;
}

}  // namespace breezly
