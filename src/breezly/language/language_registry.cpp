#include "breezly/language/language_registry.hpp"

#include <algorithm>
#include <utility>
#include <vector>

namespace breezly {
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

void hash_combine(std::size_t& seed, std::size_t value) noexcept {
    if constexpr (sizeof(std::size_t) >= 8) {
        seed ^= value + static_cast<std::size_t>(0x9e3779b97f4a7c15ULL) + (seed << 6) + (seed >> 2);
    } else {
        seed ^= value + static_cast<std::size_t>(0x9e3779b9U) + (seed << 6) + (seed >> 2);
    }
}

}  // namespace

std::size_t LanguageRegistry::PairHash::operator()(const LanguagePair& pair) const noexcept {
    const std::hash<std::string> hasher;
    std::size_t seed = hasher(pair.source);
    hash_combine(seed, hasher(pair.target));
    return seed;
}

Result<LanguageTag> LanguageRegistry::register_language(std::string_view tag,
                                                        std::string_view display_name) {
    auto resolved = resolve_tag(tag);
    if (!resolved) {
        return std::move(resolved).error();
    }
    LanguageTag canonical = std::move(resolved).value();
    languages_.insert(canonical);
    if (!display_name.empty()) {
        display_names_[canonical] = std::string(display_name);
    }
    return canonical;
}

Result<LanguagePair> LanguageRegistry::register_pair(const LanguagePair& pair) {
    // Validate both endpoints before mutating registry state so invalid calls leave no partial
    // language entries behind.
    auto src = resolve_tag(pair.source);
    if (!src) {
        return std::move(src).error();
    }
    auto dst = resolve_tag(pair.target);
    if (!dst) {
        return std::move(dst).error();
    }
    LanguagePair normalized{std::move(src).value(), std::move(dst).value()};
    languages_.insert(normalized.source);
    languages_.insert(normalized.target);
    pairs_.insert(normalized);
    return normalized;
}

Result<LanguageTag> LanguageRegistry::register_alias(std::string_view alias,
                                                     std::string_view canonical_tag) {
    if (alias.empty()) {
        return TranslationError{
            TranslationErrorCode::invalid_argument, "Language alias must not be empty", {}};
    }
    const std::string lower_alias = to_lower_ascii(alias);
    if (lower_alias == "auto") {
        return TranslationError{TranslationErrorCode::invalid_argument,
                                "Language alias 'auto' is reserved for automatic detection",
                                {}};
    }
    auto canonical = register_language(canonical_tag);
    if (!canonical) {
        return std::move(canonical).error();
    }
    const LanguageTag& target = canonical.value();
    aliases_[lower_alias] = target;

    auto norm_alias = normalize_language_tag(alias);
    if (norm_alias && norm_alias.value() != target) {
        const LanguageTag& old_tag = norm_alias.value();
        // Rewrite chained aliases that previously pointed to old_tag.
        for (auto& [alias_key, mapped_tag] : aliases_) {
            if (mapped_tag == old_tag) {
                mapped_tag = target;
            }
        }
        if (languages_.erase(old_tag) > 0) {
            auto dn_it = display_names_.find(old_tag);
            if (dn_it != display_names_.end()) {
                if (!display_names_.contains(target)) {
                    display_names_.emplace(target, std::move(dn_it->second));
                }
                display_names_.erase(dn_it);
            }
        }
        std::vector<LanguagePair> to_rekey;
        for (const auto& p : pairs_) {
            if (p.source == old_tag || p.target == old_tag) {
                to_rekey.push_back(p);
            }
        }
        for (const auto& old_pair : to_rekey) {
            pairs_.erase(old_pair);
            LanguagePair updated{
                old_pair.source == old_tag ? target : old_pair.source,
                old_pair.target == old_tag ? target : old_pair.target,
            };
            if (updated.source != updated.target) {
                pairs_.insert(std::move(updated));
            }
        }
    }
    return canonical;
}

Result<LanguageRegistry> LanguageRegistry::from_engine(
    const ITranslationEngine& engine, const std::vector<LanguagePair>& candidate_pairs) {
    LanguageRegistry registry;
    for (const auto& candidate : candidate_pairs) {
        auto src = normalize_language_tag(candidate.source);
        if (!src) {
            return std::move(src).error();
        }
        auto dst = normalize_language_tag(candidate.target);
        if (!dst) {
            return std::move(dst).error();
        }
        LanguagePair normalized{std::move(src).value(), std::move(dst).value()};
        if (engine.supports(normalized)) {
            auto reg = registry.register_pair(normalized);
            if (!reg) {
                return std::move(reg).error();
            }
        }
    }
    return registry;
}

Result<LanguageTag> LanguageRegistry::resolve_tag(std::string_view tag_or_alias) const {
    if (tag_or_alias.empty()) {
        return TranslationError{
            TranslationErrorCode::invalid_argument, "Language tag or alias must not be empty", {}};
    }
    const auto alias_it = aliases_.find(to_lower_ascii(tag_or_alias));
    if (alias_it != aliases_.end()) {
        return alias_it->second;
    }
    return normalize_language_tag(tag_or_alias);
}

bool LanguageRegistry::has_language(std::string_view tag_or_alias) const {
    auto resolved = resolve_tag(tag_or_alias);
    if (!resolved) {
        return false;
    }
    return languages_.contains(resolved.value());
}

bool LanguageRegistry::supports_pair(const LanguagePair& pair) const {
    auto src = resolve_tag(pair.source);
    auto dst = resolve_tag(pair.target);
    if (!src || !dst) {
        return false;
    }
    return pairs_.contains(LanguagePair{std::move(src).value(), std::move(dst).value()});
}

std::string_view LanguageRegistry::display_name(std::string_view tag_or_alias) const {
    auto resolved = resolve_tag(tag_or_alias);
    if (!resolved) {
        return {};
    }
    const auto it = display_names_.find(resolved.value());
    if (it == display_names_.end()) {
        return {};
    }
    return it->second;
}

std::vector<LanguageTag> LanguageRegistry::languages() const {
    std::vector<LanguageTag> out(languages_.begin(), languages_.end());
    std::sort(out.begin(), out.end());
    return out;
}

std::vector<LanguagePair> LanguageRegistry::pairs() const {
    std::vector<LanguagePair> out(pairs_.begin(), pairs_.end());
    std::sort(out.begin(), out.end(), [](const LanguagePair& a, const LanguagePair& b) {
        if (a.source != b.source) {
            return a.source < b.source;
        }
        return a.target < b.target;
    });
    return out;
}

}  // namespace breezly
