#pragma once

#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "breezly_translate/result.hpp"

namespace breezly_translate {

enum class PlaceholderKind {
    braced_variable,  // e.g. {player_name}, {count:d}
    identifier,       // e.g. NPC_001, QUEST_42
    url,              // e.g. https://example.com/path
    html_or_xml_tag,  // e.g. <br/>, <span class="x">, </span>
    inline_code,      // e.g. `foo()`
};

struct PlaceholderProtectionOptions {
    bool protect_braced_variables = true;
    bool protect_identifiers = true;
    bool protect_urls = true;
    bool protect_html_tags = true;
    bool protect_inline_code = true;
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

// Protects structured tokens (variables, IDs, URLs, tags, inline code, custom literals)
// during translation and verifies exact 1:1 restoration afterward.
class PlaceholderProtector {
   public:
    explicit PlaceholderProtector(PlaceholderProtectionOptions options = {});

    [[nodiscard]] Result<ProtectedText> protect(std::string_view text) const;

    // Restores protected spans in translated output.
    // Fails with placeholder_corrupted if any token is missing or duplicated.
    [[nodiscard]] Result<std::string> restore(std::string_view translated_text,
                                              const std::vector<ProtectedSpan>& spans) const;

   private:
    PlaceholderProtectionOptions options_;
};

}  // namespace breezly_translate
