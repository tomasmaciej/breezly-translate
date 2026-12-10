#pragma once

#include "breezly_translate/resource/model_provider.hpp"

namespace breezly_translate {

// One resident slot, exclusive leases, no background workers or memory governor.
// Different model identities replace the previous model before loading.
class StandaloneModelProvider final : public IModelProvider {
   public:
    StandaloneModelProvider();
    ~StandaloneModelProvider() override;
    StandaloneModelProvider(const StandaloneModelProvider&) = delete;
    StandaloneModelProvider& operator=(const StandaloneModelProvider&) = delete;

    Result<ModelLease> acquire(const std::shared_ptr<ITranslationBackend>& backend,
                               const ModelDescriptor& model, std::stop_token stop = {}) override;

   private:
    struct State;
    std::shared_ptr<State> state_;
};

}  // namespace breezly_translate
