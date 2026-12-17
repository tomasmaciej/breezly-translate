#include "breezly/engines/bergamot/bergamot_engine.hpp"

#include <new>
#include <utility>

#include "breezly/engines/bergamot/bergamot_config_builder.hpp"

namespace breezly::engines {
namespace {

#ifndef BREEZLY_HAS_BERGAMOT_SDK
class UnlinkedBergamotRuntime final : public IBergamotRuntime {
   public:
    bool is_available() const noexcept override {
        return false;
    }

    Result<std::unique_ptr<IBergamotModelSession>> load_session(const ModelPackageEntry& package,
                                                                const BergamotRuntimeConfig&,
                                                                std::stop_token) override {
        return TranslationError{
            TranslationErrorCode::engine_unavailable,
            "Mozilla Bergamot native SDK is not linked (configure with "
            "-DBREEZLY_BERGAMOT_SDK_DIR=<path> or inject an IBergamotRuntime implementation)",
            package.engine_id,
        };
    }
};
#endif

class BergamotTranslationModel final : public ITranslationModel {
   public:
    BergamotTranslationModel(std::string engine_id, std::unique_ptr<IBergamotModelSession> session)
        : engine_id_(std::move(engine_id)), session_(std::move(session)) {}

    Result<EngineTranslationResult> translate(const EngineTranslationRequest& request,
                                              std::stop_token stop) override {
        if (stop.stop_requested()) {
            return TranslationError{TranslationErrorCode::cancelled, "Translation cancelled",
                                    engine_id_};
        }
        try {
            auto translated = session_->translate(request.languages, request.text, stop);
            if (!translated) {
                auto err = std::move(translated).error();
                if (err.engine_id.empty()) {
                    err.engine_id = engine_id_;
                }
                return err;
            }
            if (stop.stop_requested()) {
                return TranslationError{TranslationErrorCode::cancelled, "Translation cancelled",
                                        engine_id_};
            }
            return EngineTranslationResult{std::move(translated).value()};
        } catch (const std::bad_alloc&) {
            return TranslationError{TranslationErrorCode::insufficient_memory,
                                    "Bergamot allocation failed", engine_id_};
        } catch (...) {
            return TranslationError{TranslationErrorCode::internal_error,
                                    "Unexpected exception in Bergamot translation model",
                                    engine_id_};
        }
    }

   private:
    std::string engine_id_;
    std::unique_ptr<IBergamotModelSession> session_;
};

}  // namespace

#ifndef BREEZLY_HAS_BERGAMOT_SDK
bool is_native_bergamot_available() noexcept {
    return false;
}

std::shared_ptr<IBergamotRuntime> make_native_bergamot_runtime() {
    return std::make_shared<UnlinkedBergamotRuntime>();
}
#endif

BergamotEngine::BergamotEngine(std::string engine_id, ModelManifest manifest,
                               bool validate_files_on_load, BergamotRuntimeConfig runtime_config,
                               std::shared_ptr<IBergamotRuntime> runtime)
    : engine_id_(std::move(engine_id)),
      manifest_(std::move(manifest)),
      validate_files_on_load_(validate_files_on_load),
      runtime_config_(std::move(runtime_config)),
      runtime_(std::move(runtime)) {}

Result<std::shared_ptr<BergamotEngine>> BergamotEngine::create(
    BergamotEngineConfig config, std::shared_ptr<IBergamotRuntime> runtime) {
    if (config.engine_id.empty()) {
        return TranslationError{
            TranslationErrorCode::invalid_argument, "Bergamot engine_id must not be empty", {}};
    }
    if (config.runtime_config.workspace_mb == 0 || config.runtime_config.beam_size == 0 ||
        config.runtime_config.cpu_threads == 0 || config.runtime_config.mini_batch_words == 0) {
        return TranslationError{TranslationErrorCode::invalid_argument,
                                "Bergamot runtime_config parameters must be greater than zero",
                                config.engine_id};
    }
    if (!is_valid_bergamot_gemm_precision(config.runtime_config.gemm_precision)) {
        return TranslationError{TranslationErrorCode::invalid_argument,
                                "Invalid characters in Bergamot gemm_precision", config.engine_id};
    }

    ModelManifest manifest;
    if (config.manifest) {
        manifest = std::move(*config.manifest);
    } else if (config.manifest_path) {
        auto loaded = ModelManifest::load_from_file(*config.manifest_path);
        if (!loaded) {
            auto err = std::move(loaded).error();
            if (err.engine_id.empty()) {
                err.engine_id = config.engine_id;
            }
            return err;
        }
        manifest = std::move(loaded).value();
    } else {
        return TranslationError{TranslationErrorCode::invalid_argument,
                                "BergamotEngineConfig requires either manifest or manifest_path",
                                config.engine_id};
    }

    try {
        if (!runtime) {
            runtime = make_native_bergamot_runtime();
        }
        return std::shared_ptr<BergamotEngine>(new BergamotEngine(
            std::move(config.engine_id), std::move(manifest), config.validate_files_on_load,
            std::move(config.runtime_config), std::move(runtime)));
    } catch (const std::bad_alloc&) {
        return TranslationError{TranslationErrorCode::insufficient_memory,
                                "Failed to allocate BergamotEngine", config.engine_id};
    } catch (...) {
        return TranslationError{TranslationErrorCode::internal_error,
                                "Unexpected exception while creating BergamotEngine",
                                config.engine_id};
    }
}

EngineDescriptor BergamotEngine::descriptor() const {
    return EngineDescriptor{engine_id_};
}

bool BergamotEngine::supports(const LanguagePair& languages) const {
    return manifest_.find_for_pair(engine_id_, languages) != nullptr;
}

Result<ModelDescriptor> BergamotEngine::resolve_model(const LanguagePair& languages) const {
    const ModelPackageEntry* entry = manifest_.find_for_pair(engine_id_, languages);
    if (!entry) {
        return TranslationError{TranslationErrorCode::model_not_found,
                                "No Bergamot model registered for language pair", engine_id_};
    }
    return entry->to_descriptor();
}

Result<std::unique_ptr<ITranslationModel>> BergamotEngine::load_model(const ModelDescriptor& model,
                                                                      std::stop_token stop) {
    if (stop.stop_requested()) {
        return TranslationError{TranslationErrorCode::cancelled, "Model load cancelled",
                                engine_id_};
    }
    if (model.engine_id != engine_id_) {
        return TranslationError{TranslationErrorCode::invalid_argument,
                                "ModelDescriptor engine_id mismatch", engine_id_};
    }
    const ModelPackageEntry* entry =
        manifest_.find_by_id(engine_id_, model.model_id, model.version);
    if (!entry) {
        return TranslationError{TranslationErrorCode::model_not_found,
                                "Bergamot model descriptor not found in manifest", engine_id_};
    }
    if (entry->artifacts.config_file && !entry->artifacts.config_file->empty() &&
        !runtime_config_.allow_external_config_file) {
        return TranslationError{
            TranslationErrorCode::invalid_argument,
            "External Bergamot config file requires "
            "BergamotRuntimeConfig::allow_external_config_file = true",
            engine_id_,
        };
    }
    if (validate_files_on_load_) {
        auto files_ok =
            ModelManifest::validate_artifacts_exist(*entry, {.require_vocab_files = true});
        if (!files_ok) {
            return std::move(files_ok).error();
        }
    }
    if (!runtime_->is_available()) {
        return TranslationError{
            TranslationErrorCode::engine_unavailable,
            "Mozilla Bergamot runtime is not available (configure with "
            "-DBREEZLY_BERGAMOT_SDK_DIR=<path> or inject an IBergamotRuntime implementation)",
            engine_id_,
        };
    }

    struct LoadGuard {
        std::mutex& m;
        std::condition_variable_any& cv;
        bool& flag;
        ~LoadGuard() {
            {
                std::lock_guard lk(m);
                flag = false;
            }
            cv.notify_all();
        }
    };

    {
        std::unique_lock lock(load_mutex_);
        if (!load_cv_.wait(lock, stop, [&] { return !loading_; }) || stop.stop_requested()) {
            return TranslationError{TranslationErrorCode::cancelled, "Model load cancelled",
                                    engine_id_};
        }
        loading_ = true;
    }
    LoadGuard guard{load_mutex_, load_cv_, loading_};

    try {
        auto session = runtime_->load_session(*entry, runtime_config_, stop);
        if (!session) {
            auto err = std::move(session).error();
            if (err.engine_id.empty()) {
                err.engine_id = engine_id_;
            }
            return err;
        }
        if (!session.value()) {
            return TranslationError{TranslationErrorCode::model_load_failed,
                                    "Bergamot runtime returned a null session", engine_id_};
        }
        if (stop.stop_requested()) {
            return TranslationError{TranslationErrorCode::cancelled, "Model load cancelled",
                                    engine_id_};
        }
        return std::unique_ptr<ITranslationModel>(
            std::make_unique<BergamotTranslationModel>(engine_id_, std::move(session).value()));
    } catch (const std::bad_alloc&) {
        return TranslationError{TranslationErrorCode::insufficient_memory,
                                "Bergamot model allocation failed", engine_id_};
    } catch (...) {
        return TranslationError{TranslationErrorCode::model_load_failed,
                                "Unexpected exception while loading Bergamot model", engine_id_};
    }
}

}  // namespace breezly::engines
