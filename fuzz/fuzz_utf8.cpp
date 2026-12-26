#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <string_view>

#include "breezly/text/utf8.hpp"

namespace {

void check(bool condition) {
    if (!condition) {
        std::abort();
    }
}

void verify_chunked(std::string_view input, bool expected_valid, std::size_t chunk_size) {
    breezly::IncrementalUtf8Validator validator;
    bool ok = true;
    for (std::size_t pos = 0; pos < input.size(); pos += chunk_size) {
        const std::size_t len = std::min(chunk_size, input.size() - pos);
        if (!validator.push(input.substr(pos, len))) {
            check(validator.pending_bytes() == 0);
            check(!validator.has_pending());
            ok = false;
            break;
        }
        check(validator.pending_bytes() <= 3);
    }
    const bool final_valid = ok && validator.finish();
    check(final_valid == expected_valid);
}

}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    const std::string_view input(reinterpret_cast<const char*>(data), size);
    const bool valid = breezly::is_valid_utf8(input);

    // Incremental validation must agree with whole-buffer validation across chunk boundaries.
    for (std::size_t step : std::array<std::size_t, 4>{1, 2, 3, 7}) {
        verify_chunked(input, valid, step);
    }

    if (valid) {
        const std::array<std::size_t, 6> cuts = {
            0, 1, size / 2, size > 0 ? size - 1 : 0, size, size + 8,
        };
        for (std::size_t max_bytes : cuts) {
            const std::size_t cut = breezly::find_last_utf8_boundary(input, max_bytes);
            check(cut <= std::min(max_bytes, size));
            check(breezly::is_valid_utf8(input.substr(0, cut)));
            check(breezly::is_valid_utf8(input.substr(cut)));
        }
    }

    return 0;
}
