#pragma once

#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "breezly/result.hpp"

namespace breezly {

enum class PlaceholderKind {
    braced_variable,  // e.g. {player_name}, {0}, {count:d}, {{count}}
    identifier,       // e.g. NPC_001, QUEST_42
    url,              // e.g. https://example.com/path
    html_or_xml_tag,  // e.g. <br/>, <span class="x">, </span>
    inline_code,      // e.g. `foo()`
    printf_spec,      // e.g. %s, %1$d, %02x, %.2f
};

struct PlaceholderProtectionOptions {
    bool protect_braced_variables = true;
    bool protect_identifiers = true;
    bool protect_urls = true;
    bool protect_html_tags = true;
    bool protect_inline_code = true;
    bool protect_printf_tokens = true;
    std::vector<std::string> custom_literals;
};

struct ProtectedSpan {
    std::string token;
    std::string original;
    PlaceholderKind kind;
};

struct ProtectedText {
    std::string text;
    std::vector<ProtectedSpan> spans;
};

// Protects structured tokens (variables, printf specifiers, IDs, URLs, tags, inline code,
// custom literals) during translation and verifies exact 1:1 restoration afterward.
class PlaceholderProtector {
   public:
    explicit PlaceholderProtector(PlaceholderProtectionOptions options = {});

    [[nodiscard]] Result<ProtectedText> protect(std::string_view text) const;

    // Same as protect(text), while ensuring generated tokens never appear inside any string
    // in avoid_substrings (e.g. glossary target terms restored prior to placeholder restoration).
    [[nodiscard]] Result<ProtectedText> protect(
        std::string_view text, const std::vector<std::string_view>& avoid_substrings) const;

    // Restores protected spans in translated output.
    // Fails with placeholder_corrupted if any token is missing or duplicated.
    [[nodiscard]] Result<std::string> restore(std::string_view translated_text,
                                              const std::vector<ProtectedSpan>& spans) const;

   private:
    struct CustomLiteralTrie;

    PlaceholderProtectionOptions options_;
    std::shared_ptr<const CustomLiteralTrie> custom_literal_trie_;
};

}  // namespace breezly
