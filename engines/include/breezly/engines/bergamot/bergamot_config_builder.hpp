#pragma once

#include <filesystem>
#include <string>
#include <string_view>

#include "breezly/engines/bergamot/bergamot_runtime.hpp"
#include "breezly/engines/common/model_manifest.hpp"
#include "breezly/result.hpp"

namespace breezly::engines {

// Validates optional gemm_precision strings (only ASCII [A-Za-z0-9_-] allowed).
[[nodiscard]] bool is_valid_bergamot_gemm_precision(std::string_view precision) noexcept;

// Infers Marian gemm-precision from a model filename (e.g. "*.intgemm.alphas.bin" ->
// "int8shiftAlphaAll", "*.intgemm.bin" -> "int8shiftAll", otherwise empty for float32 default).
[[nodiscard]] std::string detect_bergamot_gemm_precision(const std::filesystem::path& model_file);

// Generates a Marian/Bergamot YAML configuration string from a validated ModelPackageEntry
// and BergamotRuntimeConfig. Used when the manifest entry does not supply an explicit config file.
[[nodiscard]] Result<std::string> build_bergamot_marian_yaml(
    const ModelPackageEntry& package, const BergamotRuntimeConfig& runtime_config);

}  // namespace breezly::engines
