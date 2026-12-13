#pragma once

#include <cstddef>
#include <memory>
#include <stop_token>
#include <string>
#include <string_view>

#include "breezly_translate/language/language_tag.hpp"
#include "breezly_translate/result.hpp"
#include "engines/common/model_manifest.hpp"

namespace breezly_translate::engines {

enum class BergamotGemmPrecision {
    int8_shift_all,
    int8_shift_alpha_all,
    float32,
};

struct BergamotRuntimeConfig {
    std::size_t workspace_mb = 64;
    std::size_t beam_size = 1;
    std::size_t cpu_threads = 1;
    bool use_shortlist = true;
    BergamotGemmPrecision gemm_precision = BergamotGemmPrecision::int8_shift_alpha_all;
};

// Loaded Bergamot/Marian model instance contract.
class IBergamotModelSession {
   public:
    virtual ~IBergamotModelSession() = default;

    [[nodiscard]] virtual Result<std::string> translate(const LanguagePair& pair,
                                                        std::string_view text,
                                                        std::stop_token stop) = 0;
};

// Low-level runtime port wrapping Mozilla's bergamot-translator / Marian NMT SDK.
// Separating this port lets BergamotEngine be fully tested without the native SDK
// and swapped cleanly when BREEZLY_TRANSLATE_HAS_BERGAMOT_SDK is enabled.
class IBergamotRuntime {
   public:
    virtual ~IBergamotRuntime() = default;

    [[nodiscard]] virtual bool is_available() const noexcept = 0;
    [[nodiscard]] virtual Result<std::unique_ptr<IBergamotModelSession>> load_session(
        const ModelPackageEntry& package, const BergamotRuntimeConfig& runtime_config,
        std::stop_token stop) = 0;
};

// Returns the default native Mozilla Bergamot runtime adapter.
// When built without BREEZLY_TRANSLATE_HAS_BERGAMOT_SDK, load_session() fails cleanly
// with TranslationErrorCode::engine_unavailable.
[[nodiscard]] std::shared_ptr<IBergamotRuntime> make_native_bergamot_runtime();

}  // namespace breezly_translate::engines
