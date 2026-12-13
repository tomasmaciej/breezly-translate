#include "breezly_translate/resource/standalone_provider.hpp"

#include <condition_variable>
#include <exception>
#include <mutex>
#include <new>
#include <utility>

namespace breezly_translate {

struct StandaloneModelProvider::State {
    std::mutex mutex;
    std::condition_variable_any available;
    bool busy = false;
    // Declare engine before model so model is destroyed first.
    std::shared_ptr<ITranslationEngine> engine;
    std::unique_ptr<ITranslationModel> model;
    std::string model_id;
    std::string version;

    struct Permit {
        std::shared_ptr<State> state;
        bool armed = false;
        explicit Permit(std::shared_ptr<State> s) : state(std::move(s)) {}
        ~Permit() {
            if (armed) {
                {
                    std::lock_guard lock(state->mutex);
                    state->busy = false;
                }
                state->available.notify_all();
            }
        }
    };
};

StandaloneModelProvider::StandaloneModelProvider() : state_(std::make_shared<State>()) {}
StandaloneModelProvider::~StandaloneModelProvider() = default;

Result<ModelLease> StandaloneModelProvider::acquire(
    const std::shared_ptr<ITranslationEngine>& engine, const ModelDescriptor& descriptor,
    std::stop_token stop) {
    const auto fail = [&](TranslationErrorCode code, const char* message) -> Result<ModelLease> {
        return TranslationError{code, message, descriptor.engine_id};
    };
    if (!engine || descriptor.model_id.empty() || descriptor.version.empty() ||
        descriptor.engine_id.empty() || descriptor.max_concurrency == 0) {
        return fail(TranslationErrorCode::invalid_argument, "Invalid engine or model descriptor");
    }
    if (stop.stop_requested()) {
        return fail(TranslationErrorCode::cancelled, "Model acquisition cancelled");
    }
    try {
        auto state = state_;
        // Allocate before claiming the slot: an allocation failure cannot leave busy set.
        auto permit = std::make_shared<State::Permit>(state);
        {
            std::unique_lock lock(state->mutex);
            if (!state->available.wait(lock, stop, [&] { return !state->busy; }) ||
                stop.stop_requested()) {
                return fail(TranslationErrorCode::cancelled, "Model acquisition cancelled");
            }
            state->busy = true;
            permit->armed = true;
        }
        // Exclusive access until permit destruction; no mutex held during engine calls.
        if (!state->model || state->engine != engine || state->model_id != descriptor.model_id ||
            state->version != descriptor.version) {
            state->model.reset();
            state->engine.reset();
            if (stop.stop_requested()) {
                return fail(TranslationErrorCode::cancelled, "Model acquisition cancelled");
            }
            auto loaded = engine->load_model(descriptor, stop);
            if (!loaded) {
                return std::move(loaded).error();
            }
            if (stop.stop_requested()) {
                return fail(TranslationErrorCode::cancelled, "Model load cancelled");
            }
            if (!loaded.value()) {
                return fail(TranslationErrorCode::model_load_failed,
                            "Engine returned a null model");
            }
            state->model_id = descriptor.model_id;
            state->version = descriptor.version;
            state->engine = engine;
            state->model = std::move(loaded).value();
        }
        if (stop.stop_requested()) {
            return fail(TranslationErrorCode::cancelled, "Model acquisition cancelled");
        }
        return ModelLease(
            std::shared_ptr<ITranslationModel>(std::move(permit), state->model.get()));
    } catch (const std::bad_alloc&) {
        return fail(TranslationErrorCode::insufficient_memory, "Model allocation failed");
    } catch (...) {
        return fail(TranslationErrorCode::model_load_failed, "Exception during model acquisition");
    }
}

}  // namespace breezly_translate
