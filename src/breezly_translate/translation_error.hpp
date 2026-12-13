#pragma once

#include <string>

namespace breezly_translate {

enum class TranslationErrorCode {
    invalid_argument,
    invalid_utf8,
    unsupported_language,
    unsupported_language_pair,
    backend_unavailable,
    model_not_found,
    model_load_failed,
    insufficient_memory,
    resource_busy,
    input_too_large,
    translation_failed,
    placeholder_corrupted,
    invalid_stream_state,
    cancelled,
    internal_error,
};

struct TranslationError {
    TranslationErrorCode code;
    std::string message;
    std::string backend_id;
};

}  // namespace breezly_translate
