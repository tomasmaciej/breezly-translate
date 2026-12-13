#include "breezly_translate/streaming/translation_stream.hpp"

#include <utility>

#include "breezly_translate/core/translation_pipeline.hpp"

namespace breezly_translate {

TranslationStream::TranslationStream(std::shared_ptr<ITranslationBackend> backend,
                                     std::shared_ptr<IModelProvider> provider,
                                     TranslatorConfig config, LanguagePair languages,
                                     StreamOptions options, std::shared_ptr<TranslationCache> cache,
                                     std::shared_ptr<const LanguageRegistry> registry)
    : backend_(std::move(backend)),
      provider_(std::move(provider)),
      config_(config),
      languages_(std::move(languages)),
      translation_options_(std::move(options.translation_options)),
      buffer_(SentenceBufferConfig{options.max_buffer_bytes}, std::move(options.segmenter)),
      cache_(std::move(cache)),
      registry_(std::move(registry)) {}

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
    auto segments = buffer_.push(chunk);
    if (!segments) {
        state_ = StreamState::failed;
        buffer_.clear();
        return std::move(segments).error();
    }
    return translate_segments(segments.value(), stop);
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
        auto translated =
            detail::run_pipeline(backend_, *provider_, config_,
                                 TranslationRequest{segment, languages_, translation_options_},
                                 stop, cache_.get(), registry_.get());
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

}  // namespace breezly_translate
