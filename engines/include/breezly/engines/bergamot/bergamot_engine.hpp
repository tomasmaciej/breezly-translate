#pragma once

#include <condition_variable>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <stop_token>
#include <string>

#include "breezly/engine/translation_engine.hpp"
#include "breezly/engines/bergamot/bergamot_runtime.hpp"
#include "breezly/engines/common/model_manifest.hpp"

namespace breezly::engines {

struct BergamotEngineConfig {
    std::string engine_id = "bergamot";
    std::optional<std::filesystem::path> manifest_path;
    std::optional<ModelManifest> manifest;
    bool validate_files_on_load = true;
    BergamotRuntimeConfig runtime_config = {};
};

// Mozilla Bergamot / Marian NMT adapter implementing Breezly::Core's ITranslationEngine.
// Keeps core completely decoupled from Marian/Bergamot headers and build dependencies.
class BergamotEngine final : public ITranslationEngine {
   public:
    [[nodiscard]] static Result<std::shared_ptr<BergamotEngine>> create(
        BergamotEngineConfig config, std::shared_ptr<IBergamotRuntime> runtime = {});

    [[nodiscard]] EngineDescriptor descriptor() const override;
    [[nodiscard]] bool supports(const LanguagePair& languages) const override;
    [[nodiscard]] Result<ModelDescriptor> resolve_model(
        const LanguagePair& languages) const override;
    [[nodiscard]] Result<std::unique_ptr<ITranslationModel>> load_model(
        const ModelDescriptor& model, std::stop_token stop = {}) override;

    [[nodiscard]] const ModelManifest& manifest() const noexcept {
        return manifest_;
    }
    [[nodiscard]] const BergamotRuntimeConfig& runtime_config() const noexcept {
        return runtime_config_;
    }

   private:
    BergamotEngine(std::string engine_id, ModelManifest manifest, bool validate_files_on_load,
                   BergamotRuntimeConfig runtime_config, std::shared_ptr<IBergamotRuntime> runtime);

    std::string engine_id_;
    ModelManifest manifest_;
    bool validate_files_on_load_;
    BergamotRuntimeConfig runtime_config_;
    std::shared_ptr<IBergamotRuntime> runtime_;
    std::mutex load_mutex_;
    std::condition_variable_any load_cv_;
    bool loading_ = false;
};

}  // namespace breezly::engines
