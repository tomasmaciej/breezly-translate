#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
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

    struct TrieNode {
        // Sorted by folded codepoint for compact storage and fast lookup.
        std::vector<std::pair<std::uint32_t, std::size_t>> children;
        // Indices into rules_ terminating at this node, sorted by descending match priority.
        std::vector<std::size_t> terminal_rules;
    };

    [[nodiscard]] static bool rule_has_higher_priority(const CompiledRule& a,
                                                       const CompiledRule& b) noexcept;
    [[nodiscard]] std::size_t get_or_create_child(std::size_t node_idx, std::uint32_t folded_cp);
    void sort_terminal_rules(std::size_t node_idx);

    LanguagePair languages_{};
    std::vector<CompiledRule> rules_;
    std::vector<TrieNode> trie_;
    // Direct O(1) root transition table for folded ASCII codepoints [0..127] (0 = no child).
    std::array<std::size_t, 128> root_ascii_{};
    std::size_t targets_with_token_prefix_ = 0;
};

}  // namespace breezly
