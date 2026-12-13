#pragma once

#include <memory>
#include <stop_token>

#include "breezly_translate/engine/translation_engine.hpp"
#include "breezly_translate/resource/model_lease.hpp"

namespace breezly_translate {

class IModelProvider {
   public:
    virtual ~IModelProvider() = default;
    // Thread-safe. Lease pins model and guarantees an execution permit respecting max_concurrency.
    // The provider must not depend on the caller retaining its own lifetime after acquire().
    virtual Result<ModelLease> acquire(const std::shared_ptr<ITranslationEngine>& engine,
                                       const ModelDescriptor& model, std::stop_token stop = {}) = 0;
};

}  // namespace breezly_translate
