#pragma once

#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "breezly_translate/backend/translation_backend.hpp"
#include "breezly_translate/language/language_tag.hpp"
#include "breezly_translate/result.hpp"

namespace breezly_translate {

// Immutable registry of supported language tags, pairs, and canonical aliases.
// Built once before translation and queried concurrently without locks.
class LanguageRegistry {
   public:
    LanguageRegistry() = default;

    // Registers a language tag (and optional canonical display name).
    [[nodiscard]] Result<LanguageTag> register_language(std::string_view tag,
                                                        std::string_view display_name = {});

    // Registers a directed source->target language pair (auto-registers both tags).
    [[nodiscard]] Result<LanguagePair> register_pair(const LanguagePair& pair);

    // Registers an alias (e.g. "polish", "pol") resolving to a canonical tag ("pl").
    [[nodiscard]] Result<LanguageTag> register_alias(std::string_view alias,
                                                     std::string_view canonical_tag);

    // Populates registry from a backend's advertised pairs.
    [[nodiscard]] static Result<LanguageRegistry> from_backend(
        const ITranslationBackend& backend, const std::vector<LanguagePair>& candidate_pairs);

    // Resolves either a registered alias or a valid BCP 47 tag into canonical form.
    [[nodiscard]] Result<LanguageTag> resolve_tag(std::string_view tag_or_alias) const;

    [[nodiscard]] bool has_language(std::string_view tag_or_alias) const;
    [[nodiscard]] bool supports_pair(const LanguagePair& pair) const;
    [[nodiscard]] std::string_view display_name(std::string_view tag_or_alias) const;
    [[nodiscard]] std::vector<LanguageTag> languages() const;
    [[nodiscard]] std::vector<LanguagePair> pairs() const;

   private:
    struct PairHash {
        std::size_t operator()(const LanguagePair& pair) const noexcept;
    };

    std::unordered_set<LanguageTag> languages_;
    std::unordered_map<LanguageTag, std::string> display_names_;
    std::unordered_map<std::string, LanguageTag> aliases_;
    std::unordered_set<LanguagePair, PairHash> pairs_;
};

}  // namespace breezly_translate
