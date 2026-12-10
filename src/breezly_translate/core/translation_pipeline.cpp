#include "breezly_translate/core/translation_pipeline.hpp"

#include <cstdint>
#include <new>
#include <utility>

namespace breezly_translate::detail {
namespace {

// Strict scalar-value UTF-8 validation (reject overlong, surrogates, truncated sequences).
bool valid_utf8(std::string_view text) {
    std::size_t i = 0;
    while (i < text.size()) {
        const auto first = static_cast<unsigned char>(text[i++]);
        if (first < 0x80) {
            continue;
        }
        std::size_t remaining;
        std::uint32_t value;
        std::uint32_t minimum;
        if (first >= 0xC2 && first <= 0xDF) {
            remaining = 1;
            value = first & 0x1F;
            minimum = 0x80;
        } else if (first >= 0xE0 && first <= 0xEF) {
            remaining = 2;
            value = first & 0x0F;
            minimum = 0x800;
        } else if (first >= 0xF0 && first <= 0xF4) {
            remaining = 3;
            value = first & 0x07;
            minimum = 0x10000;
        } else {
            return false;
        }
        if (remaining > text.size() - i) {
            return false;
        }
        for (std::size_t j = 0; j < remaining; ++j) {
            const auto next = static_cast<unsigned char>(text[i++]);
            if ((next & 0xC0) != 0x80) {
                return false;
            }
            value = (value << 6) | (next & 0x3F);
        }
        if (value < minimum || value > 0x10FFFF || (value >= 0xD800 && value <= 0xDFFF)) {
            return false;
        }
    }
    return true;
}

}  // namespace

Result<TranslationResult> run_pipeline(const std::shared_ptr<ITranslationBackend>& backend,
                                       IModelProvider& provider, const TranslatorConfig& config,
                                       const TranslationRequest& request, std::stop_token stop) {
    std::string backend_id;
    const auto fail = [&](TranslationErrorCode code,
                          const char* message) -> Result<TranslationResult> {
        return TranslationError{code, message, backend_id};
    };
    try {
        if (stop.stop_requested()) {
            return fail(TranslationErrorCode::cancelled, "Translation cancelled");
        }
        if (request.text.size() > config.max_input_bytes) {
            return fail(TranslationErrorCode::input_too_large,
                        "Input exceeds configured byte limit");
        }
        if (!valid_utf8(request.text)) {
            return fail(TranslationErrorCode::invalid_utf8, "Input is not valid UTF-8");
        }
        auto source = normalize_language_tag(request.languages.source);
        auto target = normalize_language_tag(request.languages.target);
        if (!source) {
            return std::move(source).error();
        }
        if (!target) {
            return std::move(target).error();
        }
        LanguagePair pair{std::move(source).value(), std::move(target).value()};
        if (stop.stop_requested()) {
            return fail(TranslationErrorCode::cancelled, "Translation cancelled");
        }
        // Identity and empty requests are explicit no-ops; no backend or model is needed.
        if (pair.source == pair.target || request.text.empty()) {
            if (request.text.size() > config.max_output_bytes) {
                return fail(TranslationErrorCode::translation_failed,
                            "Output exceeds configured byte limit");
            }
            return TranslationResult{request.text, std::move(pair), {}, {}, {}};
        }
        if (!backend) {
            return fail(TranslationErrorCode::backend_unavailable,
                        "No translation backend configured");
        }
        backend_id = backend->descriptor().backend_id;
        if (backend_id.empty()) {
            return fail(TranslationErrorCode::internal_error, "Backend identity is empty");
        }
        if (!backend->supports(pair)) {
            return fail(TranslationErrorCode::unsupported_language_pair,
                        "Backend does not support pair");
        }
        auto resolved = backend->resolve_model(pair);
        if (!resolved) {
            return std::move(resolved).error();
        }
        const auto& model = resolved.value();
        if (model.backend_id != backend_id || model.model_id.empty() || model.version.empty() ||
            model.max_concurrency == 0 || !model.supports(pair)) {
            return fail(TranslationErrorCode::internal_error, "Inconsistent model descriptor");
        }
        if (model.max_input_bytes && request.text.size() > *model.max_input_bytes) {
            return fail(TranslationErrorCode::input_too_large, "Input exceeds model byte limit");
        }
        if (stop.stop_requested()) {
            return fail(TranslationErrorCode::cancelled, "Translation cancelled");
        }
        auto translated = [&]() -> Result<BackendTranslationResult> {
            auto lease = provider.acquire(backend, model, stop);
            if (!lease) {
                return std::move(lease).error();
            }
            if (!lease.value()) {
                return TranslationError{TranslationErrorCode::internal_error,
                                        "Provider returned an empty lease", backend_id};
            }
            if (stop.stop_requested()) {
                return TranslationError{TranslationErrorCode::cancelled, "Translation cancelled",
                                        backend_id};
            }
            return lease.value().model().translate({request.text, pair}, stop);
        }();  // Release the lease before postprocessing.
        if (stop.stop_requested()) {
            return fail(TranslationErrorCode::cancelled, "Translation cancelled");
        }
        if (!translated) {
            return std::move(translated).error();
        }
        auto& output = translated.value().text;
        if (output.size() > config.max_output_bytes) {
            return fail(TranslationErrorCode::translation_failed,
                        "Output exceeds configured byte limit");
        }
        if (!valid_utf8(output)) {
            return fail(TranslationErrorCode::translation_failed,
                        "Backend output is not valid UTF-8");
        }
        return TranslationResult{std::move(output), std::move(pair), backend_id, model.model_id,
                                 model.version};
    } catch (const std::bad_alloc&) {
        return fail(TranslationErrorCode::insufficient_memory, "Translation allocation failed");
    } catch (...) {
        return fail(TranslationErrorCode::internal_error,
                    "Unexpected exception at translation boundary");
    }
}

}  // namespace breezly_translate::detail
