#include "breezly_translate/text/glossary.hpp"

#include <algorithm>
#include <cstdint>
#include <vector>

#include "breezly_translate/text/utf8.hpp"

namespace breezly_translate {
namespace {

std::string to_lower_ascii(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    for (char ch : text) {
        if (ch >= 'A' && ch <= 'Z') {
            out.push_back(static_cast<char>(ch - 'A' + 'a'));
        } else {
            out.push_back(ch);
        }
    }
    return out;
}

bool equals_rule(std::string_view candidate, const GlossaryRule& rule) {
    if (rule.case_sensitive) {
        return candidate == rule.source_term;
    }
    return to_lower_ascii(candidate) == to_lower_ascii(rule.source_term);
}

std::string make_glossary_token(std::size_t index) {
    return "__BREEZLY_GLOSSARY_" + std::to_string(index) + "__";
}

}  // namespace

Glossary::Glossary(LanguagePair languages) : languages_(std::move(languages)) {}

Result<std::monostate> Glossary::add_rule(std::string_view source_term,
                                          std::string_view target_term, bool case_sensitive) {
    if (source_term.empty() || target_term.empty()) {
        return TranslationError{TranslationErrorCode::invalid_argument,
                                "Glossary source and target terms must not be empty",
                                {}};
    }
    if (!is_valid_utf8(source_term) || !is_valid_utf8(target_term)) {
        return TranslationError{
            TranslationErrorCode::invalid_utf8, "Glossary terms must be valid UTF-8", {}};
    }
    for (auto& existing : rules_) {
        if (existing.source_term == source_term && existing.case_sensitive == case_sensitive) {
            existing.target_term = std::string(target_term);
            return std::monostate{};
        }
    }
    rules_.push_back(GlossaryRule{
        std::string(source_term),
        std::string(target_term),
        case_sensitive,
    });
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

    // Sort candidate rules by descending source_term length so longer terms match first.
    std::vector<const GlossaryRule*> ordered;
    ordered.reserve(rules_.size());
    for (const auto& rule : rules_) {
        ordered.push_back(&rule);
    }
    std::sort(ordered.begin(), ordered.end(), [](const GlossaryRule* a, const GlossaryRule* b) {
        if (a->source_term.size() != b->source_term.size()) {
            return a->source_term.size() > b->source_term.size();
        }
        return a->source_term < b->source_term;
    });

    std::string out;
    out.reserve(text.size());
    std::unordered_map<std::string, std::string> replacements;
    std::size_t next_id = 0;

    std::size_t i = 0;
    while (i < text.size()) {
        bool skipped = false;
        for (const auto& skip : skip_tokens) {
            if (!skip.empty() && i + skip.size() <= text.size() &&
                text.substr(i, skip.size()) == skip) {
                out.append(skip);
                i += skip.size();
                skipped = true;
                break;
            }
        }
        if (skipped) {
            continue;
        }

        bool matched = false;
        for (const GlossaryRule* rule : ordered) {
            const std::size_t len = rule->source_term.size();
            if (i + len <= text.size() && equals_rule(text.substr(i, len), *rule)) {
                std::string token;
                do {
                    token = make_glossary_token(next_id++);
                } while (replacements.contains(token) ||
                         text.find(token) != std::string_view::npos);
                replacements.emplace(token, rule->target_term);
                out.append(token);
                i += len;
                matched = true;
                break;
            }
        }
        if (!matched) {
            out.push_back(text[i]);
            ++i;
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

    std::string result(translated_text);
    for (const auto& [token, target_term] : replacements) {
        std::size_t first_pos = result.find(token);
        if (first_pos == std::string::npos) {
            return TranslationError{TranslationErrorCode::placeholder_corrupted,
                                    "Missing glossary placeholder in translated output",
                                    {}};
        }
        std::size_t second_pos = result.find(token, first_pos + token.size());
        if (second_pos != std::string::npos) {
            return TranslationError{TranslationErrorCode::placeholder_corrupted,
                                    "Duplicate glossary placeholder in translated output",
                                    {}};
        }
        result.replace(first_pos, token.size(), target_term);
    }
    return result;
}

}  // namespace breezly_translate
