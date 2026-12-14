#pragma once

#include <cstddef>
#include <memory>
#include <optional>
#include <stop_token>
#include <string_view>
#include <vector>

#include "breezly/cache/translation_cache.hpp"
#include "breezly/language/language_registry.hpp"
#include "breezly/resource/model_provider.hpp"
#include "breezly/result.hpp"
#include "breezly/streaming/sentence_buffer.hpp"
#include "breezly/translation_types.hpp"

namespace breezly {

enum class StreamState {
    active,
    finished,
    cancelled,
    failed,
};

struct StreamOptions {
    std::size_t max_buffer_bytes = 4096;
    std::shared_ptr<const ISentenceSegmenter> segmenter = {};
    TranslationOptions translation_options = {};
    // When set on a stream created from TranslationSession, overrides session's use_cache setting.
    std::optional<bool> use_cache_override = {};
};

// Synchronous, single-consumer streaming translator.
// Buffers incremental chunks, segments sentences, and preserves output ordering.
class TranslationStream {
   public:
    TranslationStream(const TranslationStream&) = delete;
    TranslationStream& operator=(const TranslationStream&) = delete;
    TranslationStream(TranslationStream&&) noexcept = default;
    TranslationStream& operator=(TranslationStream&&) noexcept = default;
    ~TranslationStream() = default;

    [[nodiscard]] StreamState state() const noexcept {
        return state_;
    }
    [[nodiscard]] const LanguagePair& languages() const noexcept {
        return languages_;
    }
    [[nodiscard]] const TranslationOptions& translation_options() const noexcept {
        return translation_options_;
    }
    [[nodiscard]] std::size_t buffered_bytes() const noexcept {
        return buffer_.buffered_bytes();
    }

    [[nodiscard]] Result<std::vector<TranslationResult>> push(std::string_view chunk,
                                                              std::stop_token stop = {});
    [[nodiscard]] Result<std::vector<TranslationResult>> finish(std::stop_token stop = {});
    void cancel() noexcept;

   private:
    friend class Translator;
    friend class TranslationSession;

    TranslationStream(std::shared_ptr<ITranslationEngine> engine,
                      std::shared_ptr<IModelProvider> provider, TranslatorConfig config,
                      LanguagePair languages, StreamOptions options,
                      std::shared_ptr<TranslationCache> cache = {},
                      std::shared_ptr<const LanguageRegistry> registry = {});

    Result<std::vector<TranslationResult>> translate_segments(
        const std::vector<std::string>& segments, std::stop_token stop);

    std::shared_ptr<ITranslationEngine> engine_;
    std::shared_ptr<IModelProvider> provider_;
    TranslatorConfig config_;
    LanguagePair languages_;
    TranslationOptions translation_options_;
    SentenceBuffer buffer_;
    std::shared_ptr<TranslationCache> cache_;
    std::shared_ptr<const LanguageRegistry> registry_;
    StreamState state_ = StreamState::active;
};

}  // namespace breezly
