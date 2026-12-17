#pragma once

#include <cstddef>
#include <memory>
#include <stop_token>
#include <string>
#include <string_view>

#include "breezly/engines/common/model_manifest.hpp"
#include "breezly/language/language_tag.hpp"
#include "breezly/result.hpp"

namespace breezly::engines {

struct BergamotRuntimeConfig {
    std::size_t cpu_threads = 1;
    std::size_t workspace_mb = 64;
    std::size_t beam_size = 1;
    std::size_t mini_batch_words = 1024;
    // Optional explicit Marian gemm-precision (e.g. "int8shiftAlphaAll", "int8shiftAll",
    // "float32"). When empty, precision is auto-detected from the model weights filename.
    std::string gemm_precision;
    // Enable Bergamot's native HTML tag preservation mode (requires soft alignment).
    bool html_mode = false;
    // Security opt-in: a manifest 'config = ...' YAML file is passed directly to Marian and can
    // override runtime_config or reference paths outside ModelManifest's sandbox. Only enable for
    // trusted manifests.
    bool allow_external_config_file = false;
};

// Active loaded Bergamot/Marian model session.
class IBergamotModelSession {
   public:
    virtual ~IBergamotModelSession() = default;

    [[nodiscard]] virtual Result<std::string> translate(const LanguagePair& pair,
                                                        std::string_view text,
                                                        std::stop_token stop = {}) = 0;
};

// Runtime factory decoupling BergamotEngine from Marian/Bergamot headers and build flags.
class IBergamotRuntime {
   public:
    virtual ~IBergamotRuntime() = default;

    [[nodiscard]] virtual bool is_available() const noexcept = 0;
    [[nodiscard]] virtual Result<std::unique_ptr<IBergamotModelSession>> load_session(
        const ModelPackageEntry& package, const BergamotRuntimeConfig& runtime_config,
        std::stop_token stop = {}) = 0;
};

// Returns true when Breezly::Bergamot was built with BREEZLY_BERGAMOT_SDK_DIR linked.
[[nodiscard]] bool is_native_bergamot_available() noexcept;

// Returns the built-in native Bergamot runtime (or an unlinked stub returning engine_unavailable
// when built without BREEZLY_BERGAMOT_SDK_DIR).
[[nodiscard]] std::shared_ptr<IBergamotRuntime> make_native_bergamot_runtime();

}  // namespace breezly::engines
