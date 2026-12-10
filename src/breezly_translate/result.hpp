#pragma once

#include <utility>
#include <variant>

#include "breezly_translate/translation_error.hpp"

namespace breezly_translate {

// Access value() only on success and error() only on failure.
// Wrong-branch access throws std::bad_variant_access.
template <typename T>
class [[nodiscard]] Result {
   public:
    Result(T value) : data_(std::in_place_index<0>, std::move(value)) {}
    Result(TranslationError error) : data_(std::in_place_index<1>, std::move(error)) {}

    [[nodiscard]] bool has_value() const noexcept {
        return data_.index() == 0;
    }
    explicit operator bool() const noexcept {
        return has_value();
    }

    T& value() & {
        return std::get<0>(data_);
    }
    const T& value() const& {
        return std::get<0>(data_);
    }
    T&& value() && {
        return std::get<0>(std::move(data_));
    }
    TranslationError& error() & {
        return std::get<1>(data_);
    }
    const TranslationError& error() const& {
        return std::get<1>(data_);
    }
    TranslationError&& error() && {
        return std::get<1>(std::move(data_));
    }

   private:
    std::variant<T, TranslationError> data_;
};

}  // namespace breezly_translate
