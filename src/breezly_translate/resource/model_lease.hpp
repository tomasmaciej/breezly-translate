#pragma once

#include <memory>
#include <utility>

#include "breezly_translate/backend/translation_model.hpp"

namespace breezly_translate {

// The shared pointer is internal: adapters may supply an aliasing pointer whose
// control block owns an external resource lease. Clients cannot copy that ownership.
class ModelLease {
   public:
    ModelLease() noexcept = default;
    explicit ModelLease(std::shared_ptr<ITranslationModel> model) noexcept
        : model_(std::move(model)) {}
    ModelLease(const ModelLease&) = delete;
    ModelLease& operator=(const ModelLease&) = delete;
    ModelLease(ModelLease&&) noexcept = default;
    ModelLease& operator=(ModelLease&&) noexcept = default;
    ~ModelLease() = default;

    explicit operator bool() const noexcept {
        return static_cast<bool>(model_);
    }
    // Precondition: lease is valid. Reference must not outlive the lease.
    ITranslationModel& model() const noexcept {
        return *model_;
    }

   private:
    std::shared_ptr<ITranslationModel> model_;
};

}  // namespace breezly_translate
