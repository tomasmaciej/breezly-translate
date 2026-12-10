#include "breezly_translate/core/translation_pipeline.hpp"

#include <new>
#include <utility>

#include "breezly_translate/text/utf8.hpp"

namespace breezly_translate::detail {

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
        if (!is_valid_utf8(request.text)) {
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
        if (!is_valid_utf8(output)) {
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
