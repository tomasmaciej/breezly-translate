#pragma once

#include <cstddef>
#include <memory>
#include <stop_token>
#include <string_view>
#include <vector>

#include "breezly_translate/cache/translation_cache.hpp"
#include "breezly_translate/language/language_registry.hpp"
#include "breezly_translate/resource/model_provider.hpp"
#include "breezly_translate/result.hpp"
#include "breezly_translate/streaming/sentence_buffer.hpp"
#include "breezly_translate/translation_types.hpp"

namespace breezly_translate {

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

    TranslationStream(std::shared_ptr<ITranslationBackend> backend,
                      std::shared_ptr<IModelProvider> provider, TranslatorConfig config,
                      LanguagePair languages, StreamOptions options,
                      std::shared_ptr<TranslationCache> cache = {},
                      std::shared_ptr<const LanguageRegistry> registry = {});

    Result<std::vector<TranslationResult>> translate_segments(
        const std::vector<std::string>& segments, std::stop_token stop);

    std::shared_ptr<ITranslationBackend> backend_;
    std::shared_ptr<IModelProvider> provider_;
    TranslatorConfig config_;
    LanguagePair languages_;
    TranslationOptions translation_options_;
    SentenceBuffer buffer_;
    std::shared_ptr<TranslationCache> cache_;
    std::shared_ptr<const LanguageRegistry> registry_;
    StreamState state_ = StreamState::active;
};

}  // namespace breezly_translate
