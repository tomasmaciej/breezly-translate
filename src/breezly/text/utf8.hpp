#pragma once

#include <cstddef>
#include <cstdint>
#include <string_view>

namespace breezly {

// Strict scalar-value UTF-8 validation (rejects overlong, surrogates, truncated sequences).
[[nodiscard]] bool is_valid_utf8(std::string_view text) noexcept;

// Returns the largest byte offset <= max_bytes that does not split a UTF-8 code point.
// Precondition: text is valid UTF-8.
[[nodiscard]] std::size_t find_last_utf8_boundary(std::string_view text,
                                                  std::size_t max_bytes) noexcept;

// Stateful incremental UTF-8 validator for chunked streaming input.
// Rejects ill-formed 2nd bytes immediately per Unicode Table 3-7 and resets state on error.
class IncrementalUtf8Validator {
   public:
    [[nodiscard]] bool push(std::string_view chunk) noexcept;
    [[nodiscard]] bool finish() const noexcept {
        return remaining_ == 0;
    }
    [[nodiscard]] bool has_pending() const noexcept {
        return remaining_ != 0;
    }
    [[nodiscard]] std::size_t pending_bytes() const noexcept {
        return pending_bytes_;
    }
    void reset() noexcept;

   private:
    std::size_t remaining_ = 0;
    std::size_t pending_bytes_ = 0;
    std::uint8_t next_min_ = 0x80;
    std::uint8_t next_max_ = 0xBF;
};

}  // namespace breezly
