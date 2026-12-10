#pragma once

#include <memory>
#include <stop_token>

#include "breezly_translate/backend/model_descriptor.hpp"
#include "breezly_translate/backend/translation_model.hpp"

namespace breezly_translate {

class ITranslationBackend {
   public:
    virtual ~ITranslationBackend() = default;
    // Metadata methods must be thread-safe; identity and model versions are immutable.
    virtual BackendDescriptor descriptor() const = 0;
    virtual bool supports(const LanguagePair& languages) const = 0;
    virtual Result<ModelDescriptor> resolve_model(const LanguagePair& languages) const = 0;
    // Called with no provider mutex held. If shared across providers, backend must synchronize
    // loading.
    virtual Result<std::unique_ptr<ITranslationModel>> load_model(const ModelDescriptor& model,
                                                                  std::stop_token stop = {}) = 0;
};

}  // namespace breezly_translate
