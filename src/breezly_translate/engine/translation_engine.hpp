#pragma once

#include <memory>
#include <stop_token>

#include "breezly_translate/engine/model_descriptor.hpp"
#include "breezly_translate/engine/translation_model.hpp"

namespace breezly_translate {

class ITranslationEngine {
   public:
    virtual ~ITranslationEngine() = default;
    // Metadata methods must be thread-safe; identity and model versions are immutable.
    virtual EngineDescriptor descriptor() const = 0;
    virtual bool supports(const LanguagePair& languages) const = 0;
    virtual Result<ModelDescriptor> resolve_model(const LanguagePair& languages) const = 0;
    // Called with no provider mutex held. If shared across providers, engine must synchronize
    // loading.
    virtual Result<std::unique_ptr<ITranslationModel>> load_model(const ModelDescriptor& model,
                                                                  std::stop_token stop = {}) = 0;
};

}  // namespace breezly_translate
