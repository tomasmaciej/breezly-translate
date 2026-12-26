#pragma once

#include <condition_variable>
#include <cstddef>
#include <memory>
#include <mutex>
#include <optional>
#include <stop_token>
#include <string>
#include <unordered_set>

#include "breezly/engine/translation_engine.hpp"
#include "breezly/engines/mlkit/mlkit_bridge.hpp"

namespace breezly::engines {

struct MlKitEngineConfig {
    std::string engine_id = "google_mlkit";
    std::string model_version = "mlkit-1";
    MlKitDownloadPolicy download_policy = MlKitDownloadPolicy::require_downloaded;
    std::size_t max_concurrency = 1;
    std::optional<std::size_t> max_input_bytes;
};

// Google ML Kit On-Device Translation adapter implementing ITranslationEngine.
// Delegates platform SDK calls (Android/iOS) through IMlKitPlatformBridge while enforcing
// offline-first policy, BCP 47 normalization, per-model load synchronization, cancellation,
// and error mapping.
class MlKitEngine final : public ITranslationEngine {
   public:
    [[nodiscard]] static Result<std::shared_ptr<MlKitEngine>> create(
        std::shared_ptr<IMlKitPlatformBridge> bridge, MlKitEngineConfig config = {});

    [[nodiscard]] EngineDescriptor descriptor() const override;
    [[nodiscard]] bool supports(const LanguagePair& languages) const override;
    [[nodiscard]] Result<ModelDescriptor> resolve_model(
        const LanguagePair& languages) const override;
    [[nodiscard]] Result<std::unique_ptr<ITranslationModel>> load_model(
        const ModelDescriptor& model, std::stop_token stop = {}) override;

    [[nodiscard]] MlKitDownloadPolicy download_policy() const noexcept {
        return download_policy_;
    }

   private:
    MlKitEngine(std::shared_ptr<IMlKitPlatformBridge> bridge, std::string engine_id,
                std::string model_version, MlKitDownloadPolicy download_policy,
                std::size_t max_concurrency, std::optional<std::size_t> max_input_bytes);

    std::shared_ptr<IMlKitPlatformBridge> bridge_;
    std::string engine_id_;
    std::string model_version_;
    MlKitDownloadPolicy download_policy_;
    std::size_t max_concurrency_;
    std::optional<std::size_t> max_input_bytes_;
    std::mutex load_mutex_;
    std::condition_variable_any load_cv_;
    std::unordered_set<std::string> loading_models_;
};

}  // namespace breezly::engines
