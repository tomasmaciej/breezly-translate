#include "breezly/text/utf8.hpp"

namespace breezly {

bool is_valid_utf8(std::string_view text) noexcept {
    IncrementalUtf8Validator validator;
    return validator.push(text) && validator.finish();
}

std::size_t find_last_utf8_boundary(std::string_view text, std::size_t max_bytes) noexcept {
    if (max_bytes >= text.size()) {
        return text.size();
    }
    std::size_t pos = max_bytes;
    while (pos > 0 && (static_cast<unsigned char>(text[pos]) & 0xC0) == 0x80) {
        --pos;
    }
    return pos;
}

bool IncrementalUtf8Validator::push(std::string_view chunk) noexcept {
    for (char ch : chunk) {
        const auto byte = static_cast<unsigned char>(ch);
        if (remaining_ == 0) {
            if (byte < 0x80) {
                continue;
            }
            if (byte >= 0xC2 && byte <= 0xDF) {
                remaining_ = 1;
                pending_bytes_ = 1;
                next_min_ = 0x80;
                next_max_ = 0xBF;
            } else if (byte == 0xE0) {
                remaining_ = 2;
                pending_bytes_ = 1;
                next_min_ = 0xA0;
                next_max_ = 0xBF;
            } else if ((byte >= 0xE1 && byte <= 0xEC) || (byte >= 0xEE && byte <= 0xEF)) {
                remaining_ = 2;
                pending_bytes_ = 1;
                next_min_ = 0x80;
                next_max_ = 0xBF;
            } else if (byte == 0xED) {
                remaining_ = 2;
                pending_bytes_ = 1;
                next_min_ = 0x80;
                next_max_ = 0x9F;
            } else if (byte == 0xF0) {
                remaining_ = 3;
                pending_bytes_ = 1;
                next_min_ = 0x90;
                next_max_ = 0xBF;
            } else if (byte >= 0xF1 && byte <= 0xF3) {
                remaining_ = 3;
                pending_bytes_ = 1;
                next_min_ = 0x80;
                next_max_ = 0xBF;
            } else if (byte == 0xF4) {
                remaining_ = 3;
                pending_bytes_ = 1;
                next_min_ = 0x80;
                next_max_ = 0x8F;
            } else {
                reset();
                return false;
            }
        } else {
            if (byte < next_min_ || byte > next_max_) {
                reset();
                return false;
            }
            next_min_ = 0x80;
            next_max_ = 0xBF;
            ++pending_bytes_;
            --remaining_;
            if (remaining_ == 0) {
                pending_bytes_ = 0;
            }
        }
    }
    return true;
}

void IncrementalUtf8Validator::reset() noexcept {
    remaining_ = 0;
    pending_bytes_ = 0;
    next_min_ = 0x80;
    next_max_ = 0xBF;
}

}  // namespace breezly
