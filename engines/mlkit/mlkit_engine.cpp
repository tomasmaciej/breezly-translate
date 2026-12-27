#include "breezly/engines/mlkit/mlkit_engine.hpp"

#include <algorithm>
#include <limits>
#include <new>
#include <utility>

namespace breezly::engines {
namespace {

bool is_ascii_alpha(char c) noexcept {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

struct StopCallbackEntry {
    using CallbackFn = void (*)(void*);

    struct Invoker {
        CallbackFn fn = nullptr;
        void* arg = nullptr;

        void operator()() const noexcept {
            if (fn) {
                fn(arg);
            }
        }
    };

    std::stop_callback<Invoker> callback;

    StopCallbackEntry(std::stop_token tok, CallbackFn fn, void* arg)
        : callback(std::move(tok), Invoker{fn, arg}) {}
};

struct StopTokenCancelCtx {
    std::stop_token stop;
};

bool stop_ctx_is_cancelled(void* ctx) {
    return ctx != nullptr && static_cast<StopTokenCancelCtx*>(ctx)->stop.stop_requested();
}

void* stop_ctx_register(void* ctx, void (*on_cancel)(void*), void* arg) {
    if (!ctx || !on_cancel) {
        return nullptr;
    }
    auto* sc = static_cast<StopTokenCancelCtx*>(ctx);
    if (!sc->stop.stop_possible()) {
        return nullptr;
    }
    auto* entry = new (std::nothrow) StopCallbackEntry(sc->stop, on_cancel, arg);
    if (!entry && sc->stop.stop_requested()) {
        on_cancel(arg);
    }
    return entry;
}

void stop_ctx_unregister(void*, void* registration) {
    delete static_cast<StopCallbackEntry*>(registration);
}

MlKitCancelToken make_cancel_token(StopTokenCancelCtx& ctx) noexcept {
    MlKitCancelToken token{};
    token.is_cancelled = &stop_ctx_is_cancelled;
    token.register_callback = &stop_ctx_register;
    token.unregister_callback = &stop_ctx_unregister;
    token.ctx = &ctx;
    return token;
}

struct CBridgeState {
    MlKitCBridgeVtable vtable;

    explicit CBridgeState(MlKitCBridgeVtable v) noexcept : vtable(v) {}
    CBridgeState(const CBridgeState&) = delete;
    CBridgeState& operator=(const CBridgeState&) = delete;

    ~CBridgeState() {
        if (vtable.destroy_user_data) {
            vtable.destroy_user_data(vtable.user_data);
        }
    }
};

class CCallbackMlKitBridge final : public IMlKitPlatformBridge {
   public:
    explicit CCallbackMlKitBridge(std::shared_ptr<CBridgeState> state) : state_(std::move(state)) {}

    bool supports_language(std::string_view mlkit_lang_code) const override {
        const std::string code(mlkit_lang_code);
        return state_->vtable.supports_language(state_->vtable.user_data, code.c_str());
    }

    Result<MlKitModelStatus> model_status(const LanguagePair& mlkit_pair) const override {
        const int rc = state_->vtable.model_status(
            state_->vtable.user_data, mlkit_pair.source.c_str(), mlkit_pair.target.c_str());
        switch (rc) {
            case 0:
                return MlKitModelStatus::downloaded;
            case 1:
                return MlKitModelStatus::not_downloaded;
            case 2:
                return MlKitModelStatus::downloading;
            case 3:
                return MlKitModelStatus::unavailable;
            default:
                return TranslationError{TranslationErrorCode::model_load_failed,
                                        "ML Kit platform bridge failed to query model status",
                                        {}};
        }
    }

    Result<std::monostate> ensure_model_downloaded(const LanguagePair& mlkit_pair,
                                                   MlKitDownloadPolicy policy,
                                                   std::stop_token stop) override {
        if (stop.stop_requested()) {
            return TranslationError{
                TranslationErrorCode::cancelled, "Model download cancelled", {}};
        }
        if (!state_->vtable.ensure_downloaded && !state_->vtable.ensure_downloaded_cancellable) {
            return TranslationError{TranslationErrorCode::engine_unavailable,
                                    "ML Kit platform bridge does not support model downloads",
                                    {}};
        }
        const bool wifi_only = (policy == MlKitDownloadPolicy::download_on_demand_wifi_only);
        int rc = kMlKitCBridgeError;
        if (state_->vtable.ensure_downloaded_cancellable) {
            StopTokenCancelCtx cancel_ctx{stop};
            MlKitCancelToken cancel_token = make_cancel_token(cancel_ctx);
            const MlKitCancelToken* cancel_ptr = stop.stop_possible() ? &cancel_token : nullptr;
            rc = state_->vtable.ensure_downloaded_cancellable(
                state_->vtable.user_data, mlkit_pair.source.c_str(), mlkit_pair.target.c_str(),
                wifi_only, cancel_ptr);
        } else {
            rc = state_->vtable.ensure_downloaded(state_->vtable.user_data,
                                                  mlkit_pair.source.c_str(),
                                                  mlkit_pair.target.c_str(), wifi_only);
        }
        if (rc == kMlKitCBridgeCancelled || stop.stop_requested()) {
            return TranslationError{
                TranslationErrorCode::cancelled, "Model download cancelled", {}};
        }
        if (rc != kMlKitCBridgeOk) {
            return TranslationError{TranslationErrorCode::model_load_failed,
                                    "ML Kit platform bridge failed to download model",
                                    {}};
        }
        return std::monostate{};
    }

    Result<std::string> translate(const LanguagePair& mlkit_pair, std::string_view text,
                                  std::stop_token stop) override {
        if (stop.stop_requested()) {
            return TranslationError{TranslationErrorCode::cancelled, "Translation cancelled", {}};
        }
        constexpr std::size_t kMaxCallbackOutputBytes = 16U * 1024U * 1024U;

        StopTokenCancelCtx cancel_ctx{stop};
        MlKitCancelToken cancel_token = make_cancel_token(cancel_ctx);
        const MlKitCancelToken* cancel_ptr = stop.stop_possible() ? &cancel_token : nullptr;

        if (state_->vtable.translate_to_sink) {
            struct SinkState {
                std::string output;
                bool written = false;
                bool limit_exceeded = false;
                bool oom = false;
            } sink_state;
            MlKitOutputSink sink{};
            sink.ctx = &sink_state;
            sink.write = [](void* ctx, const char* data, std::size_t len) -> bool {
                auto* s = static_cast<SinkState*>(ctx);
                if (!s || (len > 0 && !data)) {
                    return false;
                }
                if (len > kMaxCallbackOutputBytes) {
                    s->limit_exceeded = true;
                    return false;
                }
                try {
                    if (len > 0) {
                        s->output.assign(data, len);
                    } else {
                        s->output.clear();
                    }
                    s->written = true;
                    return true;
                } catch (const std::bad_alloc&) {
                    s->oom = true;
                    return false;
                } catch (...) {
                    return false;
                }
            };
            const int rc = state_->vtable.translate_to_sink(
                state_->vtable.user_data, mlkit_pair.source.c_str(), mlkit_pair.target.c_str(),
                text.data(), text.size(), &sink, cancel_ptr);
            if (rc == kMlKitCBridgeCancelled || stop.stop_requested()) {
                return TranslationError{
                    TranslationErrorCode::cancelled, "Translation cancelled", {}};
            }
            if (sink_state.oom) {
                return TranslationError{TranslationErrorCode::insufficient_memory,
                                        "Failed to allocate ML Kit translation output",
                                        {}};
            }
            if (sink_state.limit_exceeded) {
                return TranslationError{TranslationErrorCode::translation_failed,
                                        "ML Kit platform bridge requested output exceeding safety "
                                        "limit",
                                        {}};
            }
            if (rc != kMlKitCBridgeOk) {
                return TranslationError{TranslationErrorCode::translation_failed,
                                        "ML Kit platform bridge translation failed",
                                        {}};
            }
            if (!sink_state.written) {
                return TranslationError{TranslationErrorCode::internal_error,
                                        "ML Kit platform bridge did not write translation output",
                                        {}};
            }
            return std::move(sink_state.output);
        }

        std::size_t capacity = 256;
        if (text.size() <= (kMaxCallbackOutputBytes - 64) / 4) {
            capacity = std::max<std::size_t>(256, text.size() * 4 + 64);
        } else if (text.size() <= (kMaxCallbackOutputBytes - 64) / 2) {
            capacity = text.size() * 2 + 64;
        } else {
            capacity = kMaxCallbackOutputBytes + 1;
        }
        std::string buffer(capacity, '\0');

        auto invoke_translate = [&](char* out_buf, std::size_t out_cap,
                                    std::size_t* out_written) -> int {
            if (state_->vtable.translate_cancellable) {
                return state_->vtable.translate_cancellable(
                    state_->vtable.user_data, mlkit_pair.source.c_str(), mlkit_pair.target.c_str(),
                    text.data(), text.size(), out_buf, out_cap, out_written, cancel_ptr);
            }
            return state_->vtable.translate(state_->vtable.user_data, mlkit_pair.source.c_str(),
                                            mlkit_pair.target.c_str(), text.data(), text.size(),
                                            out_buf, out_cap, out_written);
        };

        std::size_t written = 0;
        int rc = invoke_translate(buffer.data(), buffer.size(), &written);
        if (rc == kMlKitCBridgeBufferTooSmall && written >= buffer.size()) {
            if (stop.stop_requested()) {
                return TranslationError{
                    TranslationErrorCode::cancelled, "Translation cancelled", {}};
            }
            if (written > kMaxCallbackOutputBytes) {
                return TranslationError{TranslationErrorCode::translation_failed,
                                        "ML Kit platform bridge requested output exceeding safety "
                                        "limit",
                                        {}};
            }
            buffer.resize(written + 1, '\0');
            std::size_t retry_written = 0;
            rc = invoke_translate(buffer.data(), buffer.size(), &retry_written);
            written = retry_written;
        }
        if (rc == kMlKitCBridgeCancelled || stop.stop_requested()) {
            return TranslationError{TranslationErrorCode::cancelled, "Translation cancelled", {}};
        }
        if (rc != kMlKitCBridgeOk) {
            return TranslationError{TranslationErrorCode::translation_failed,
                                    "ML Kit platform bridge translation failed",
                                    {}};
        }
        if (written >= buffer.size()) {
            return TranslationError{TranslationErrorCode::internal_error,
                                    "ML Kit platform bridge reported invalid output length",
                                    {}};
        }
        buffer.resize(written);
        return buffer;
    }

    std::optional<std::size_t> max_input_bytes() const noexcept override {
        if (state_->vtable.max_input_bytes == 0) {
            return std::nullopt;
        }
        return state_->vtable.max_input_bytes;
    }

   private:
    std::shared_ptr<CBridgeState> state_;
};

class MlKitTranslationModel final : public ITranslationModel {
   public:
    MlKitTranslationModel(std::string engine_id, std::shared_ptr<IMlKitPlatformBridge> bridge,
                          LanguagePair mlkit_pair)
        : engine_id_(std::move(engine_id)),
          bridge_(std::move(bridge)),
          mlkit_pair_(std::move(mlkit_pair)) {}

    Result<EngineTranslationResult> translate(const EngineTranslationRequest& request,
                                              std::stop_token stop) override {
        if (stop.stop_requested()) {
            return TranslationError{TranslationErrorCode::cancelled, "Translation cancelled",
                                    engine_id_};
        }
        try {
            auto translated = bridge_->translate(mlkit_pair_, request.text, stop);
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
                                    "ML Kit allocation failed", engine_id_};
        } catch (...) {
            return TranslationError{TranslationErrorCode::internal_error,
                                    "Unexpected exception in ML Kit translation model", engine_id_};
        }
    }

   private:
    std::string engine_id_;
    std::shared_ptr<IMlKitPlatformBridge> bridge_;
    LanguagePair mlkit_pair_;
};

LanguagePair to_mlkit_pair(const IMlKitPlatformBridge& bridge, const LanguagePair& canonical) {
    return LanguagePair{
        bridge.canonicalize_language(to_mlkit_language_code(canonical.source)),
        bridge.canonicalize_language(to_mlkit_language_code(canonical.target)),
    };
}

std::string canonicalize_legacy_primary(std::string_view primary) {
    if (primary.size() == 2) {
        const auto lo = [](char c) noexcept -> char {
            return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
        };
        const char c0 = lo(primary[0]);
        const char c1 = lo(primary[1]);
        if (c0 == 'i' && c1 == 'w') {
            return "he";
        }
        if (c0 == 'i' && c1 == 'n') {
            return "id";
        }
        if (c0 == 'j' && c1 == 'i') {
            return "yi";
        }
    }
    return std::string(primary);
}

}  // namespace

std::string to_mlkit_language_code(std::string_view canonical_bcp47_tag) {
    const std::size_t first_dash = canonical_bcp47_tag.find('-');
    if (first_dash == std::string_view::npos) {
        return canonicalize_legacy_primary(canonical_bcp47_tag);
    }
    const std::string primary =
        canonicalize_legacy_primary(canonical_bcp47_tag.substr(0, first_dash));
    const std::size_t second_dash = canonical_bcp47_tag.find('-', first_dash + 1);
    const std::string_view second_subtag =
        second_dash == std::string_view::npos
            ? canonical_bcp47_tag.substr(first_dash + 1)
            : canonical_bcp47_tag.substr(first_dash + 1, second_dash - (first_dash + 1));
    // Preserve 4-letter ISO 15924 script subtag (e.g. "zh-Hant-TW" -> "zh-Hant"), strip region.
    // Google ML Kit's "zh" model represents Simplified Chinese, so normalize "zh-Hans" -> "zh"
    // here to keep supports() consistent with model_status() across C/Android/iOS bridges.
    if (second_subtag.size() == 4 && is_ascii_alpha(second_subtag[0]) &&
        is_ascii_alpha(second_subtag[1]) && is_ascii_alpha(second_subtag[2]) &&
        is_ascii_alpha(second_subtag[3])) {
        std::string with_script = primary + "-";
        with_script.append(second_subtag);
        if (with_script.size() == 7 && (with_script[0] == 'z' || with_script[0] == 'Z') &&
            (with_script[1] == 'h' || with_script[1] == 'H') && with_script[2] == '-' &&
            (with_script[3] == 'h' || with_script[3] == 'H') &&
            (with_script[4] == 'a' || with_script[4] == 'A') &&
            (with_script[5] == 'n' || with_script[5] == 'N') &&
            (with_script[6] == 's' || with_script[6] == 'S')) {
            return "zh";
        }
        return with_script;
    }
    return primary;
}

Result<std::shared_ptr<IMlKitPlatformBridge>> make_c_mlkit_bridge(MlKitCBridgeVtable vtable) {
    if (!vtable.supports_language || !vtable.model_status ||
        (!vtable.translate && !vtable.translate_cancellable && !vtable.translate_to_sink)) {
        return TranslationError{TranslationErrorCode::invalid_argument,
                                "ML Kit C bridge requires supports_language, model_status, and "
                                "translate callbacks",
                                {}};
    }
    try {
        auto destroy_cb = vtable.destroy_user_data;
        vtable.destroy_user_data = nullptr;
        auto state = std::make_shared<CBridgeState>(vtable);
        auto bridge = std::make_shared<CCallbackMlKitBridge>(state);
        // Commit ownership of user_data only after all allocations succeed.
        state->vtable.destroy_user_data = destroy_cb;
        return std::shared_ptr<IMlKitPlatformBridge>(std::move(bridge));
    } catch (const std::bad_alloc&) {
        return TranslationError{
            TranslationErrorCode::insufficient_memory, "Failed to allocate ML Kit C bridge", {}};
    } catch (...) {
        return TranslationError{TranslationErrorCode::internal_error,
                                "Unexpected exception while creating ML Kit C bridge",
                                {}};
    }
}

MlKitEngine::MlKitEngine(std::shared_ptr<IMlKitPlatformBridge> bridge, std::string engine_id,
                         std::string model_version, MlKitDownloadPolicy download_policy,
                         std::size_t max_concurrency, std::optional<std::size_t> max_input_bytes)
    : bridge_(std::move(bridge)),
      engine_id_(std::move(engine_id)),
      model_version_(std::move(model_version)),
      download_policy_(download_policy),
      max_concurrency_(max_concurrency),
      max_input_bytes_(max_input_bytes) {}

Result<std::shared_ptr<MlKitEngine>> MlKitEngine::create(
    std::shared_ptr<IMlKitPlatformBridge> bridge, MlKitEngineConfig config) {
    if (!bridge) {
        return TranslationError{TranslationErrorCode::engine_unavailable,
                                "ML Kit platform bridge must not be null", config.engine_id};
    }
    if (config.engine_id.empty() || config.model_version.empty() || config.max_concurrency == 0 ||
        (config.max_input_bytes && *config.max_input_bytes == 0)) {
        return TranslationError{TranslationErrorCode::invalid_argument, "Invalid MlKitEngineConfig",
                                config.engine_id};
    }
    try {
        return std::shared_ptr<MlKitEngine>(new MlKitEngine(
            std::move(bridge), std::move(config.engine_id), std::move(config.model_version),
            config.download_policy, config.max_concurrency, config.max_input_bytes));
    } catch (const std::bad_alloc&) {
        return TranslationError{TranslationErrorCode::insufficient_memory,
                                "Failed to allocate MlKitEngine", config.engine_id};
    } catch (...) {
        return TranslationError{TranslationErrorCode::internal_error,
                                "Unexpected exception while creating MlKitEngine",
                                config.engine_id};
    }
}

EngineDescriptor MlKitEngine::descriptor() const {
    return EngineDescriptor{engine_id_};
}

bool MlKitEngine::supports(const LanguagePair& languages) const {
    try {
        const LanguagePair mlkit_pair = to_mlkit_pair(*bridge_, languages);
        if (mlkit_pair.source.empty() || mlkit_pair.target.empty() ||
            mlkit_pair.source == mlkit_pair.target) {
            return false;
        }
        return bridge_->supports_language(mlkit_pair.source) &&
               bridge_->supports_language(mlkit_pair.target);
    } catch (...) {
        return false;
    }
}

Result<ModelDescriptor> MlKitEngine::resolve_model(const LanguagePair& languages) const {
    try {
        if (!supports(languages)) {
            return TranslationError{TranslationErrorCode::unsupported_language_pair,
                                    "ML Kit does not support language pair", engine_id_};
        }
        const LanguagePair mlkit_pair = to_mlkit_pair(*bridge_, languages);
        ModelDescriptor desc;
        desc.model_id = "mlkit-" + mlkit_pair.source + "-" + mlkit_pair.target;
        desc.engine_id = engine_id_;
        desc.version = model_version_;
        desc.supported_pairs = {languages};
        desc.max_concurrency = max_concurrency_;
        desc.max_input_bytes = max_input_bytes_ ? max_input_bytes_ : bridge_->max_input_bytes();
        return desc;
    } catch (const std::bad_alloc&) {
        return TranslationError{TranslationErrorCode::insufficient_memory,
                                "ML Kit model descriptor allocation failed", engine_id_};
    } catch (...) {
        return TranslationError{TranslationErrorCode::internal_error,
                                "Unexpected exception while resolving ML Kit model", engine_id_};
    }
}

Result<std::unique_ptr<ITranslationModel>> MlKitEngine::load_model(const ModelDescriptor& model,
                                                                   std::stop_token stop) {
    try {
        if (stop.stop_requested()) {
            return TranslationError{TranslationErrorCode::cancelled, "Model load cancelled",
                                    engine_id_};
        }
        if (model.engine_id != engine_id_ || model.version != model_version_ ||
            model.supported_pairs.empty()) {
            return TranslationError{TranslationErrorCode::invalid_argument,
                                    "Invalid ML Kit model descriptor", engine_id_};
        }
        const LanguagePair& requested_pair = model.supported_pairs.front();
        if (!supports(requested_pair)) {
            return TranslationError{TranslationErrorCode::unsupported_language_pair,
                                    "ML Kit does not support language pair", engine_id_};
        }
        const LanguagePair mlkit_pair = to_mlkit_pair(*bridge_, requested_pair);
        const std::string expected_model_id =
            "mlkit-" + mlkit_pair.source + "-" + mlkit_pair.target;
        if (model.model_id != expected_model_id) {
            return TranslationError{TranslationErrorCode::invalid_argument,
                                    "ML Kit model_id does not match language pair", engine_id_};
        }

        struct LoadGuard {
            std::mutex& m;
            std::condition_variable_any& cv;
            std::unordered_set<std::string>& active;
            const std::string& model_id;
            ~LoadGuard() {
                {
                    std::lock_guard lk(m);
                    active.erase(model_id);
                }
                cv.notify_all();
            }
        };
        {
            std::unique_lock lock(load_mutex_);
            if (!load_cv_.wait(lock, stop,
                               [&] { return !loading_models_.contains(expected_model_id); }) ||
                stop.stop_requested()) {
                return TranslationError{TranslationErrorCode::cancelled, "Model load cancelled",
                                        engine_id_};
            }
            loading_models_.insert(expected_model_id);
        }
        LoadGuard guard{load_mutex_, load_cv_, loading_models_, expected_model_id};

        auto status = bridge_->model_status(mlkit_pair);
        if (!status) {
            auto err = std::move(status).error();
            if (err.engine_id.empty()) {
                err.engine_id = engine_id_;
            }
            return err;
        }
        if (status.value() == MlKitModelStatus::unavailable) {
            return TranslationError{TranslationErrorCode::unsupported_language_pair,
                                    "ML Kit model is unavailable for language pair", engine_id_};
        }
        if (status.value() != MlKitModelStatus::downloaded) {
            if (download_policy_ == MlKitDownloadPolicy::require_downloaded) {
                if (status.value() == MlKitModelStatus::downloading) {
                    return TranslationError{TranslationErrorCode::resource_busy,
                                            "ML Kit model download is currently in progress",
                                            engine_id_};
                }
                return TranslationError{TranslationErrorCode::model_not_found,
                                        "ML Kit model is not downloaded on device", engine_id_};
            }
            auto dl = bridge_->ensure_model_downloaded(mlkit_pair, download_policy_, stop);
            if (!dl) {
                auto err = std::move(dl).error();
                if (err.engine_id.empty()) {
                    err.engine_id = engine_id_;
                }
                return err;
            }
        }
        if (stop.stop_requested()) {
            return TranslationError{TranslationErrorCode::cancelled, "Model load cancelled",
                                    engine_id_};
        }
        return std::unique_ptr<ITranslationModel>(
            std::make_unique<MlKitTranslationModel>(engine_id_, bridge_, mlkit_pair));
    } catch (const std::bad_alloc&) {
        return TranslationError{TranslationErrorCode::insufficient_memory,
                                "ML Kit model allocation failed", engine_id_};
    } catch (...) {
        return TranslationError{TranslationErrorCode::model_load_failed,
                                "Unexpected exception while loading ML Kit model", engine_id_};
    }
}

}  // namespace breezly::engines
