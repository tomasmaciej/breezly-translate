#pragma once

#include <string>
#include <string_view>

#include "breezly_translate/result.hpp"

namespace breezly_translate {

using LanguageTag = std::string;

struct LanguagePair {
    LanguageTag source;
    LanguageTag target;
    bool operator==(const LanguagePair&) const = default;
};

// MVP: two/three-letter language, optional script, optional region.
// Returns canonical ASCII casing, not a registry-validated BCP 47 tag.
[[nodiscard]] Result<LanguageTag> normalize_language_tag(std::string_view tag);

}  // namespace breezly_translate
