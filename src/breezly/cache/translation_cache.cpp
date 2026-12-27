#include "breezly/cache/translation_cache.hpp"

#include <functional>
#include <limits>
#include <utility>

namespace breezly {
namespace {

void hash_combine(std::size_t& seed, std::size_t value) noexcept {
    if constexpr (sizeof(std::size_t) >= 8) {
        seed ^= value + static_cast<std::size_t>(0x9e3779b97f4a7c15ULL) + (seed << 6) + (seed >> 2);
    } else {
        seed ^= value + static_cast<std::size_t>(0x9e3779b9U) + (seed << 6) + (seed >> 2);
    }
}

}  // namespace

std::size_t TranslationCache::KeyPtrHash::operator()(const TranslationCacheKey* k) const noexcept {
    std::size_t seed = 0;
    const std::hash<std::string> hasher;
    hash_combine(seed, hasher(k->languages.source));
    hash_combine(seed, hasher(k->languages.target));
    hash_combine(seed, hasher(k->engine_id));
    hash_combine(seed, hasher(k->model_id));
    hash_combine(seed, hasher(k->model_version));
    hash_combine(seed, hasher(k->prepared_text));
    hash_combine(seed, hasher(k->token_signature));
    return seed;
}

TranslationCache::TranslationCache(TranslationCacheConfig config) : config_(config) {}

std::size_t TranslationCache::estimate_bytes(const TranslationCacheKey& key,
                                             const std::string& value) noexcept {
    constexpr std::size_t kMax = std::numeric_limits<std::size_t>::max();
    constexpr std::size_t kEntryOverheadBytes = sizeof(Entry) + 64;
    std::size_t total = kEntryOverheadBytes;
    const auto add_sat = [&](std::size_t n) noexcept {
        total = (n > kMax - total) ? kMax : (total + n);
    };
    add_sat(key.languages.source.size());
    add_sat(key.languages.target.size());
    add_sat(key.engine_id.size());
    add_sat(key.model_id.size());
    add_sat(key.model_version.size());
    add_sat(key.prepared_text.size());
    add_sat(key.token_signature.size());
    add_sat(value.size());
    return total;
}

std::optional<std::string> TranslationCache::get(const TranslationCacheKey& key) {
    std::lock_guard lock(mutex_);
    if (config_.max_entries == 0 || config_.max_bytes == 0) {
        ++misses_;
        return std::nullopt;
    }
    const auto it = index_.find(&key);
    if (it == index_.end()) {
        ++misses_;
        return std::nullopt;
    }
    ++hits_;
    lru_.splice(lru_.begin(), lru_, it->second);
    return it->second->value;
}

void TranslationCache::put(TranslationCacheKey key, std::string translated_text) {
    std::lock_guard lock(mutex_);
    if (config_.max_entries == 0 || config_.max_bytes == 0) {
        return;
    }
    const std::size_t entry_bytes = estimate_bytes(key, translated_text);
    if (entry_bytes > config_.max_bytes) {
        return;
    }
    const auto existing = index_.find(&key);
    if (existing != index_.end()) {
        current_bytes_ -= existing->second->approx_bytes;
        existing->second->value = std::move(translated_text);
        existing->second->approx_bytes = entry_bytes;
        lru_.splice(lru_.begin(), lru_, existing->second);
        while (lru_.size() > 1 && entry_bytes > config_.max_bytes - current_bytes_) {
            const auto& back = lru_.back();
            current_bytes_ -= back.approx_bytes;
            index_.erase(&back.key);
            lru_.pop_back();
            ++evictions_;
        }
        current_bytes_ += entry_bytes;
        evict_if_needed();
        return;
    }
    while (!lru_.empty() && (lru_.size() >= config_.max_entries ||
                             entry_bytes > config_.max_bytes - current_bytes_)) {
        const auto& back = lru_.back();
        current_bytes_ -= back.approx_bytes;
        index_.erase(&back.key);
        lru_.pop_back();
        ++evictions_;
    }
    lru_.push_front(Entry{std::move(key), std::move(translated_text), entry_bytes});
    try {
        index_.emplace(&lru_.front().key, lru_.begin());
    } catch (...) {
        lru_.pop_front();
        throw;
    }
    current_bytes_ += entry_bytes;
    evict_if_needed();
}

void TranslationCache::clear() {
    std::lock_guard lock(mutex_);
    index_.clear();
    lru_.clear();
    current_bytes_ = 0;
}

TranslationCacheStats TranslationCache::stats() const {
    std::lock_guard lock(mutex_);
    return TranslationCacheStats{
        .entries = lru_.size(),
        .bytes = current_bytes_,
        .hits = hits_,
        .misses = misses_,
        .evictions = evictions_,
    };
}

void TranslationCache::evict_if_needed() {
    while (!lru_.empty() &&
           (lru_.size() > config_.max_entries || current_bytes_ > config_.max_bytes)) {
        const auto& back = lru_.back();
        current_bytes_ -= back.approx_bytes;
        index_.erase(&back.key);
        lru_.pop_back();
        ++evictions_;
    }
}

}  // namespace breezly
