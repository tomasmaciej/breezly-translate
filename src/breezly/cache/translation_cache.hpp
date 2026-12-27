#pragma once

#include <cstddef>
#include <cstdint>
#include <list>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>

#include "breezly/language/language_tag.hpp"
#include "breezly/translation_types.hpp"

namespace breezly {

struct TranslationCacheConfig {
    std::size_t max_entries = 1024;
    std::size_t max_bytes = 4 * 1024 * 1024;
};

struct TranslationCacheStats {
    std::size_t entries = 0;
    std::size_t bytes = 0;
    std::uint64_t hits = 0;
    std::uint64_t misses = 0;
    std::uint64_t evictions = 0;
};

struct TranslationCacheKey {
    LanguagePair languages;
    std::string engine_id;
    std::string model_id;
    std::string model_version;
    std::string prepared_text;
    // Canonical signature of active placeholder/glossary token IDs so entries produced under
    // different masking stages never collide even when prepared_text is byte-identical.
    std::string token_signature = {};

    bool operator==(const TranslationCacheKey&) const = default;
};

// Thread-safe bounded LRU cache for engine translation outputs.
// Keyed by normalized language pair, engine/model identity + version, prepared text, and
// active placeholder/glossary token signature so glossary/placeholder changes never collide
// and restoration still validates placeholders on cache hits.
class TranslationCache {
   public:
    explicit TranslationCache(TranslationCacheConfig config = {});

    TranslationCache(const TranslationCache&) = delete;
    TranslationCache& operator=(const TranslationCache&) = delete;

    [[nodiscard]] std::optional<std::string> get(const TranslationCacheKey& key);
    void put(TranslationCacheKey key, std::string translated_text);
    void clear();

    [[nodiscard]] TranslationCacheStats stats() const;
    [[nodiscard]] TranslationCacheConfig config() const noexcept {
        return config_;
    }

   private:
    struct KeyPtrHash {
        std::size_t operator()(const TranslationCacheKey* k) const noexcept;
    };

    struct KeyPtrEqual {
        bool operator()(const TranslationCacheKey* a, const TranslationCacheKey* b) const noexcept {
            return *a == *b;
        }
    };

    struct Entry {
        TranslationCacheKey key;
        std::string value;
        std::size_t approx_bytes = 0;
    };

    static std::size_t estimate_bytes(const TranslationCacheKey& key,
                                      const std::string& value) noexcept;
    void evict_if_needed();

    TranslationCacheConfig config_;
    mutable std::mutex mutex_;
    std::list<Entry> lru_;
    std::unordered_map<const TranslationCacheKey*, std::list<Entry>::iterator, KeyPtrHash,
                       KeyPtrEqual>
        index_;
    std::size_t current_bytes_ = 0;
    std::uint64_t hits_ = 0;
    std::uint64_t misses_ = 0;
    std::uint64_t evictions_ = 0;
};

}  // namespace breezly
