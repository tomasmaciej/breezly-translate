#include "breezly_translate/translator.hpp"

#include <utility>

#include "breezly_translate/core/translation_pipeline.hpp"
#include "breezly_translate/resource/standalone_provider.hpp"

namespace breezly_translate {

Translator::Translator(std::shared_ptr<ITranslationBackend> backend, TranslatorConfig config,
                       std::shared_ptr<IModelProvider> provider)
    : backend_(std::move(backend)),
      config_(config),
      provider_(provider ? std::move(provider) : std::make_shared<StandaloneModelProvider>()) {}

Result<TranslationResult> Translator::translate(const TranslationRequest& request,
                                                std::stop_token stop) const {
    return detail::run_pipeline(backend_, *provider_, config_, request, stop);
}

}  // namespace breezly_translate
