#include "breezly/streaming/translation_stream.hpp"

#include <new>
#include <utility>

#include "breezly/core/translation_pipeline.hpp"

namespace breezly {

TranslationStream::TranslationStream(std::shared_ptr<ITranslationEngine> engine,
                                     std::shared_ptr<IModelProvider> provider,
                                     TranslatorConfig config, LanguagePair languages,
                                     StreamOptions options, std::shared_ptr<TranslationCache> cache,
                                     std::shared_ptr<const LanguageRegistry> registry)
    : engine_(std::move(engine)),
      provider_(std::move(provider)),
      config_(config),
      languages_(std::move(languages)),
      translation_options_(std::move(options.translation_options)),
      buffer_(SentenceBufferConfig{options.max_buffer_bytes}, std::move(options.segmenter)),
      cache_(std::move(cache)),
      registry_(std::move(registry)) {
    if (options.use_cache_override) {
        translation_options_.use_cache = *options.use_cache_override;
    }
}

TranslationStream::TranslationStream(TranslationStream&& other) noexcept
    : engine_(std::move(other.engine_)),
      provider_(std::move(other.provider_)),
      config_(other.config_),
      languages_(std::move(other.languages_)),
      translation_options_(std::move(other.translation_options_)),
      buffer_(std::move(other.buffer_)),
      cache_(std::move(other.cache_)),
      registry_(std::move(other.registry_)),
      state_(other.state_) {
    other.state_ = StreamState::failed;
    other.buffer_.clear();
}

TranslationStream& TranslationStream::operator=(TranslationStream&& other) noexcept {
    if (this != &other) {
        engine_ = std::move(other.engine_);
        provider_ = std::move(other.provider_);
        config_ = other.config_;
        languages_ = std::move(other.languages_);
        translation_options_ = std::move(other.translation_options_);
        buffer_ = std::move(other.buffer_);
        cache_ = std::move(other.cache_);
        registry_ = std::move(other.registry_);
        state_ = other.state_;
        other.state_ = StreamState::failed;
        other.buffer_.clear();
    }
    return *this;
}

Result<std::vector<TranslationResult>> TranslationStream::push(std::string_view chunk,
                                                               std::stop_token stop) {
    if (state_ != StreamState::active) {
        return TranslationError{TranslationErrorCode::invalid_stream_state,
                                "Cannot push to a non-active translation stream",
                                {}};
    }
    if (stop.stop_requested()) {
        cancel();
        return TranslationError{
            TranslationErrorCode::cancelled, "Translation stream cancelled", {}};
    }
    try {
        auto segments = buffer_.push(chunk);
        if (!segments) {
            state_ = StreamState::failed;
            buffer_.clear();
            return std::move(segments).error();
        }
        return translate_segments(segments.value(), stop);
    } catch (const std::bad_alloc&) {
        state_ = StreamState::failed;
        buffer_.clear();
        return TranslationError{
            TranslationErrorCode::insufficient_memory, "Translation stream allocation failed", {}};
    } catch (...) {
        state_ = StreamState::failed;
        buffer_.clear();
        return TranslationError{
            TranslationErrorCode::internal_error, "Unexpected exception in translation stream", {}};
    }
}

Result<std::vector<TranslationResult>> TranslationStream::finish(std::stop_token stop) {
    if (state_ != StreamState::active) {
        return TranslationError{TranslationErrorCode::invalid_stream_state,
                                "Cannot finish a non-active translation stream",
                                {}};
    }
    if (stop.stop_requested()) {
        cancel();
        return TranslationError{
            TranslationErrorCode::cancelled, "Translation stream cancelled", {}};
    }
    try {
        auto segments = buffer_.finish();
        if (!segments) {
            state_ = StreamState::failed;
            buffer_.clear();
            return std::move(segments).error();
        }
        auto translated = translate_segments(segments.value(), stop);
        if (!translated) {
            return std::move(translated).error();
        }
        state_ = StreamState::finished;
        return translated;
    } catch (const std::bad_alloc&) {
        state_ = StreamState::failed;
        buffer_.clear();
        return TranslationError{
            TranslationErrorCode::insufficient_memory, "Translation stream allocation failed", {}};
    } catch (...) {
        state_ = StreamState::failed;
        buffer_.clear();
        return TranslationError{
            TranslationErrorCode::internal_error, "Unexpected exception in translation stream", {}};
    }
}

void TranslationStream::cancel() noexcept {
    if (state_ == StreamState::active) {
        state_ = StreamState::cancelled;
    }
    buffer_.clear();
}

Result<std::vector<TranslationResult>> TranslationStream::translate_segments(
    const std::vector<std::string>& segments, std::stop_token stop) {
    std::vector<TranslationResult> results;
    results.reserve(segments.size());
    for (const auto& segment : segments) {
        if (stop.stop_requested()) {
            cancel();
            return TranslationError{
                TranslationErrorCode::cancelled, "Translation stream cancelled", {}};
        }
        if (!provider_) {
            state_ = StreamState::failed;
            buffer_.clear();
            return TranslationError{TranslationErrorCode::invalid_stream_state,
                                    "TranslationStream is in a moved-from state",
                                    {}};
        }
        auto translated =
            detail::run_pipeline(engine_, *provider_, config_, segment, languages_,
                                 translation_options_, stop, cache_.get(), registry_.get());
        if (!translated) {
            if (translated.error().code == TranslationErrorCode::cancelled) {
                cancel();
            } else {
                state_ = StreamState::failed;
                buffer_.clear();
            }
            return std::move(translated).error();
        }
        results.push_back(std::move(translated).value());
    }
    return results;
}

}  // namespace breezly
