#pragma once

#include <atomic>
#include <functional>
#include <stdexcept>

#include "breezly_translate/backend/translation_backend.hpp"

namespace breezly_translate::test {

struct MockState {
    std::atomic<int> loads{0};
    std::atomic<int> destroyed{0};
    std::atomic<int> calls{0};
    std::atomic<int> active{0};
    std::atomic<int> peak{0};
    std::atomic<bool> fail_load{false};
    std::atomic<bool> throw_load{false};
    // Configure before starting operations; do not mutate during calls.
    std::function<Result<BackendTranslationResult>(const BackendTranslationRequest&,
                                                   std::stop_token)>
        on_translate;
};

class MockModel final : public ITranslationModel {
   public:
    explicit MockModel(std::shared_ptr<MockState> state) : state_(std::move(state)) {}
    ~MockModel() override {
        ++state_->destroyed;
    }
    Result<BackendTranslationResult> translate(const BackendTranslationRequest& request,
                                               std::stop_token stop) override {
        ++state_->calls;
        const int active = ++state_->active;
        struct Guard {
            std::atomic<int>& counter;
            ~Guard() {
                --counter;
            }
        } guard{state_->active};
        int peak = state_->peak.load();
        while (peak < active && !state_->peak.compare_exchange_weak(peak, active)) {
        }
        if (state_->on_translate) {
            return state_->on_translate(request, stop);
        }
        return BackendTranslationResult{std::string(request.text)};
    }

   private:
    std::shared_ptr<MockState> state_;
};

class MockBackend final : public ITranslationBackend {
   public:
    std::shared_ptr<MockState> state = std::make_shared<MockState>();
    std::optional<std::size_t> max_input_bytes;
    bool bad_descriptor = false;
    bool null_model = false;
    bool missing_model = false;

    BackendDescriptor descriptor() const override {
        return {"mock"};
    }
    bool supports(const LanguagePair& pair) const override {
        return pair == LanguagePair{"en", "pl"} || pair == LanguagePair{"pl", "en"};
    }
    Result<ModelDescriptor> resolve_model(const LanguagePair& pair) const override {
        if (missing_model) {
            return TranslationError{TranslationErrorCode::model_not_found, "Missing model", "mock"};
        }
        ModelDescriptor result;
        result.model_id = pair.source + "-" + pair.target;
        result.backend_id = bad_descriptor ? "wrong" : "mock";
        result.version = "1";
        result.supported_pairs = {pair};
        result.max_input_bytes = max_input_bytes;
        return result;
    }
    Result<std::unique_ptr<ITranslationModel>> load_model(const ModelDescriptor&,
                                                          std::stop_token stop) override {
        ++state->loads;
        if (state->throw_load) {
            throw std::runtime_error("test load exception");
        }
        if (state->fail_load || stop.stop_requested()) {
            return TranslationError{stop.stop_requested() ? TranslationErrorCode::cancelled
                                                          : TranslationErrorCode::model_load_failed,
                                    "Mock load failed", "mock"};
        }
        if (null_model) {
            return std::unique_ptr<ITranslationModel>{};
        }
        return std::unique_ptr<ITranslationModel>(std::make_unique<MockModel>(state));
    }
};

}  // namespace breezly_translate::test
