#pragma once

#include <cstddef>
#include <string>
#include <string_view>
#include <unordered_map>
#include <variant>
#include <vector>

#include "breezly/language/language_tag.hpp"
#include "breezly/result.hpp"

namespace breezly {

struct GlossaryRule {
    std::string source_term;
    std::string target_term;
    bool case_sensitive = true;
    bool match_whole_word = false;
};

// Terminology mapping for a specific language pair.
// Applied before translation via placeholder tokens and restored after translation.
class Glossary {
   public:
    Glossary() = default;
    explicit Glossary(LanguagePair languages);

    [[nodiscard]] const LanguagePair& languages() const noexcept {
        return languages_;
    }
    [[nodiscard]] bool empty() const noexcept {
        return rules_.empty();
    }
    [[nodiscard]] std::size_t size() const noexcept {
        return rules_.size();
    }
    [[nodiscard]] std::vector<std::string_view> target_terms() const;

    [[nodiscard]] Result<std::monostate> add_rule(std::string_view source_term,
                                                  std::string_view target_term,
                                                  bool case_sensitive = true,
                                                  bool match_whole_word = false);

    struct MaskedText {
        std::string text;
        std::unordered_map<std::string, std::string> replacements;
    };

    // Replaces occurrences of glossary terms with unique placeholders.
    // Returns invalid_utf8 if input is invalid UTF-8.
    [[nodiscard]] Result<MaskedText> apply_before_translation(std::string_view text) const;

    // Replaces occurrences of glossary terms while copying any opaque tokens in
    // skip_tokens verbatim without matching inside them.
    [[nodiscard]] Result<MaskedText> apply_before_translation(
        std::string_view text, const std::vector<std::string>& skip_tokens) const;

    // Restores glossary target terms from placeholders in translated output.
    // Returns placeholder_corrupted if any expected placeholder is missing or duplicated.
    [[nodiscard]] Result<std::string> restore_after_translation(
        std::string_view translated_text,
        const std::unordered_map<std::string, std::string>& replacements) const;

   private:
    struct CompiledRule {
        GlossaryRule rule;
        std::string normalized_source;
    };

    void sort_rules();

    LanguagePair languages_{};
    std::vector<CompiledRule> rules_;
};

}  // namespace breezly
