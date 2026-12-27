#include "breezly/language/language_detector.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "breezly/text/utf8.hpp"

namespace breezly {
namespace {

// Decodes next UTF-8 scalar value from already-validated UTF-8 text.
std::uint32_t next_codepoint(std::string_view text, std::size_t& index) noexcept {
    const auto b0 = static_cast<unsigned char>(text[index++]);
    if (b0 < 0x80) {
        return b0;
    }
    if ((b0 & 0xE0) == 0xC0) {
        const auto b1 = static_cast<unsigned char>(text[index++]);
        return ((b0 & 0x1FU) << 6) | (b1 & 0x3FU);
    }
    if ((b0 & 0xF0) == 0xE0) {
        const auto b1 = static_cast<unsigned char>(text[index++]);
        const auto b2 = static_cast<unsigned char>(text[index++]);
        return ((b0 & 0x0FU) << 12) | ((b1 & 0x3FU) << 6) | (b2 & 0x3FU);
    }
    const auto b1 = static_cast<unsigned char>(text[index++]);
    const auto b2 = static_cast<unsigned char>(text[index++]);
    const auto b3 = static_cast<unsigned char>(text[index++]);
    return ((b0 & 0x07U) << 18) | ((b1 & 0x3FU) << 12) | ((b2 & 0x3FU) << 6) | (b3 & 0x3FU);
}

void append_utf8(std::string& out, std::uint32_t cp) {
    if (cp < 0x80) {
        out.push_back(static_cast<char>(cp));
    } else if (cp < 0x800) {
        out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp < 0x10000) {
        out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else {
        out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    }
}

bool is_latin_letter(std::uint32_t cp) noexcept {
    if ((cp >= 'A' && cp <= 'Z') || (cp >= 'a' && cp <= 'z')) {
        return true;
    }
    if (cp >= 0x00C0 && cp <= 0x00FF && cp != 0x00D7 && cp != 0x00F7) {
        return true;
    }
    if (cp >= 0x0100 && cp <= 0x024F) {
        return true;
    }
    if (cp >= 0x1E00 && cp <= 0x1EFF) {
        return true;
    }
    return false;
}

std::uint32_t to_lower_latin(std::uint32_t cp) noexcept {
    if (cp >= 'A' && cp <= 'Z') {
        return cp + ('a' - 'A');
    }
    if ((cp >= 0x00C0 && cp <= 0x00D6) || (cp >= 0x00D8 && cp <= 0x00DE)) {
        return cp + 0x20;
    }
    if (cp == 0x0178) {
        return 0x00FF;  // Ÿ -> ÿ
    }
    if (cp == 0x1E9E) {
        return 0x00DF;  // ẞ -> ß
    }
    if (cp == 0x0130) {
        return 0x0130;  // Keep Turkish dotted İ distinct for non-supported Latin calibration
    }
    // Latin Extended-A uppercase -> lowercase pairs
    if (cp >= 0x0100 && cp <= 0x017E) {
        if ((cp <= 0x0136 && (cp % 2 == 0)) || (cp >= 0x0139 && cp <= 0x0147 && (cp % 2 == 1)) ||
            (cp >= 0x014A && cp <= 0x0176 && (cp % 2 == 0)) ||
            (cp >= 0x0179 && cp <= 0x017D && (cp % 2 == 1))) {
            return cp + 1;
        }
    }
    if (cp == 0x01A0 || cp == 0x01AF || cp == 0x0218 || cp == 0x021A) {
        return cp + 1;  // Ơ->ơ, Ư->ư, Ș->ș, Ț->ț
    }
    if (cp >= 0x1EA0 && cp <= 0x1EF8 && (cp % 2 == 0)) {
        return cp + 1;  // Vietnamese Latin Extended Additional
    }
    return cp;
}

bool is_other_latin_specific(std::uint32_t low) noexcept {
    switch (low) {
        case 0x00E5:  // å (sv/no/da)
        case 0x00E6:  // æ (no/da/is)
        case 0x00F0:  // ð (is)
        case 0x00F8:  // ø (no/da)
        case 0x00FE:  // þ (is)
        case 0x0101:  // ā (lv)
        case 0x0103:  // ă (ro/vi)
        case 0x010D:  // č (cs/sk/hr/sl/lt/lv)
        case 0x010F:  // ď (cs/sk)
        case 0x0111:  // đ (hr/vi)
        case 0x0113:  // ē (lv)
        case 0x0117:  // ė (lt)
        case 0x011B:  // ě (cs)
        case 0x011F:  // ğ (tr)
        case 0x0123:  // ģ (lv)
        case 0x012B:  // ī (lv)
        case 0x012F:  // į (lt)
        case 0x0130:  // İ (tr)
        case 0x0131:  // ı (tr)
        case 0x0137:  // ķ (lv)
        case 0x013A:  // ĺ (sk)
        case 0x013C:  // ļ (lv)
        case 0x013E:  // ľ (sk)
        case 0x0146:  // ņ (lv)
        case 0x0148:  // ň (cs/sk)
        case 0x0151:  // ő (hu)
        case 0x0155:  // ŕ (sk)
        case 0x0159:  // ř (cs)
        case 0x015F:  // ş (tr/ro)
        case 0x0161:  // š (cs/sk/hr/sl/lt/lv)
        case 0x0163:  // ţ (ro)
        case 0x0165:  // ť (cs/sk)
        case 0x016B:  // ū (lt/lv)
        case 0x016F:  // ů (cs)
        case 0x0171:  // ű (hu)
        case 0x0173:  // ų (lt)
        case 0x017E:  // ž (cs/sk/hr/sl/lt/lv)
        case 0x01A1:  // ơ (vi)
        case 0x01B0:  // ư (vi)
        case 0x0219:  // ș (ro)
        case 0x021B:  // ț (ro)
            return true;
        default:
            return (low >= 0x1EA0 && low <= 0x1EF9);
    }
}

bool is_combining_diacritic(std::uint32_t cp) noexcept {
    return (cp >= 0x0300 && cp <= 0x036F) || (cp >= 0x1AB0 && cp <= 0x1AFF) ||
           (cp >= 0x1DC0 && cp <= 0x1DFF) || (cp >= 0x20D0 && cp <= 0x20FF) ||
           (cp >= 0xFE20 && cp <= 0xFE2F);
}

// Composes common NFD (base letter + combining diacritic) sequences into lowercase NFC
// codepoints so macOS/iOS NFD text preserves diacritic weights and lexicon matching.
std::uint32_t compose_latin_nfd(std::uint32_t base_low, bool was_upper_i,
                                std::uint32_t mark) noexcept {
    switch (mark) {
        case 0x0300:  // grave
            switch (base_low) {
                case 'a':
                    return 0x00E0;  // à
                case 0x00E2:
                    return 0x1EA7;  // ầ
                case 0x0103:
                    return 0x1EB1;  // ằ
                case 'e':
                    return 0x00E8;  // è
                case 0x00EA:
                    return 0x1EC1;  // ề
                case 'i':
                    return 0x00EC;  // ì
                case 'o':
                    return 0x00F2;  // ò
                case 0x00F4:
                    return 0x1ED3;  // ồ
                case 0x01A1:
                    return 0x1EDD;  // ờ
                case 'u':
                    return 0x00F9;  // ù
                case 0x01B0:
                    return 0x1EEB;  // ừ
                case 'y':
                    return 0x1EF3;  // ỳ
                default:
                    return 0;
            }
        case 0x0301:  // acute
            switch (base_low) {
                case 'a':
                    return 0x00E1;  // á
                case 0x00E2:
                    return 0x1EA5;  // ấ
                case 0x0103:
                    return 0x1EAF;  // ắ
                case 'c':
                    return 0x0107;  // ć
                case 'e':
                    return 0x00E9;  // é
                case 0x00EA:
                    return 0x1EBF;  // ế
                case 'i':
                    return 0x00ED;  // í
                case 'l':
                    return 0x013A;  // ĺ
                case 'n':
                    return 0x0144;  // ń
                case 'o':
                    return 0x00F3;  // ó
                case 0x00F4:
                    return 0x1ED1;  // ố
                case 0x01A1:
                    return 0x1EDB;  // ớ
                case 'r':
                    return 0x0155;  // ŕ
                case 's':
                    return 0x015B;  // ś
                case 'u':
                    return 0x00FA;  // ú
                case 0x01B0:
                    return 0x1EE9;  // ứ
                case 'y':
                    return 0x00FD;  // ý
                case 'z':
                    return 0x017A;  // ź
                default:
                    return 0;
            }
        case 0x0302:  // circumflex
            switch (base_low) {
                case 'a':
                    return 0x00E2;  // â
                case 0x1EA1:
                    return 0x1EAD;  // ậ (canonical NFD: a + U+0323 + U+0302)
                case 'e':
                    return 0x00EA;  // ê
                case 0x1EB9:
                    return 0x1EC7;  // ệ (canonical NFD: e + U+0323 + U+0302)
                case 'i':
                    return 0x00EE;  // î
                case 'o':
                    return 0x00F4;  // ô
                case 0x1ECD:
                    return 0x1ED9;  // ộ (canonical NFD: o + U+0323 + U+0302)
                case 'u':
                    return 0x00FB;  // û
                default:
                    return 0;
            }
        case 0x0303:  // tilde
            switch (base_low) {
                case 'a':
                    return 0x00E3;  // ã
                case 0x00E2:
                    return 0x1EAB;  // ẫ
                case 0x0103:
                    return 0x1EB5;  // ẵ
                case 'e':
                    return 0x1EBD;  // ẽ
                case 0x00EA:
                    return 0x1EC5;  // ễ
                case 'i':
                    return 0x0129;  // ĩ
                case 'n':
                    return 0x00F1;  // ñ
                case 'o':
                    return 0x00F5;  // õ
                case 0x00F4:
                    return 0x1ED7;  // ỗ
                case 0x01A1:
                    return 0x1EE1;  // ỡ
                case 'u':
                    return 0x0169;  // ũ
                case 0x01B0:
                    return 0x1EEF;  // ữ
                case 'y':
                    return 0x1EF9;  // ỹ
                default:
                    return 0;
            }
        case 0x0304:  // macron
            switch (base_low) {
                case 'a':
                    return 0x0101;  // ā
                case 'e':
                    return 0x0113;  // ē
                case 'i':
                    return 0x012B;  // ī
                case 'u':
                    return 0x016B;  // ū
                default:
                    return 0;
            }
        case 0x0306:  // breve
            switch (base_low) {
                case 'a':
                    return 0x0103;  // ă
                case 0x1EA1:
                    return 0x1EB7;  // ặ (canonical NFD: a + U+0323 + U+0306)
                case 'g':
                    return 0x011F;  // ğ
                default:
                    return 0;
            }
        case 0x0307:  // dot above
            if (was_upper_i) {
                return 0x0130;  // Turkish İ (I + U+0307)
            }
            switch (base_low) {
                case 'e':
                    return 0x0117;  // ė
                case 'z':
                    return 0x017C;  // ż
                default:
                    return 0;
            }
        case 0x0308:  // diaeresis / umlaut
            switch (base_low) {
                case 'a':
                    return 0x00E4;  // ä
                case 'e':
                    return 0x00EB;  // ë
                case 'i':
                    return 0x00EF;  // ï
                case 'o':
                    return 0x00F6;  // ö
                case 'u':
                    return 0x00FC;  // ü
                case 'y':
                    return 0x00FF;  // ÿ
                default:
                    return 0;
            }
        case 0x0309:  // hook above (Vietnamese)
            switch (base_low) {
                case 'a':
                    return 0x1EA3;  // ả
                case 0x00E2:
                    return 0x1EA9;  // ẩ
                case 0x0103:
                    return 0x1EB3;  // ẳ
                case 'e':
                    return 0x1EBB;  // ẻ
                case 0x00EA:
                    return 0x1EC3;  // ể
                case 'i':
                    return 0x1EC9;  // ỉ
                case 'o':
                    return 0x1ECF;  // ỏ
                case 0x00F4:
                    return 0x1ED5;  // ổ
                case 0x01A1:
                    return 0x1EDF;  // ở
                case 'u':
                    return 0x1EE7;  // ủ
                case 0x01B0:
                    return 0x1EED;  // ử
                case 'y':
                    return 0x1EF7;  // ỷ
                default:
                    return 0;
            }
        case 0x030A:  // ring above
            switch (base_low) {
                case 'a':
                    return 0x00E5;  // å
                case 'u':
                    return 0x016F;  // ů
                default:
                    return 0;
            }
        case 0x030B:  // double acute
            switch (base_low) {
                case 'o':
                    return 0x0151;  // ő
                case 'u':
                    return 0x0171;  // ű
                default:
                    return 0;
            }
        case 0x030C:  // caron
            switch (base_low) {
                case 'c':
                    return 0x010D;  // č
                case 'd':
                    return 0x010F;  // ď
                case 'e':
                    return 0x011B;  // ě
                case 'l':
                    return 0x013E;  // ľ
                case 'n':
                    return 0x0148;  // ň
                case 'r':
                    return 0x0159;  // ř
                case 's':
                    return 0x0161;  // š
                case 't':
                    return 0x0165;  // ť
                case 'z':
                    return 0x017E;  // ž
                default:
                    return 0;
            }
        case 0x031B:  // horn (Vietnamese)
            switch (base_low) {
                case 'o':
                    return 0x01A1;  // ơ
                case 'u':
                    return 0x01B0;  // ư
                default:
                    return 0;
            }
        case 0x0323:  // dot below (Vietnamese)
            switch (base_low) {
                case 'a':
                    return 0x1EA1;  // ạ
                case 0x00E2:
                    return 0x1EAD;  // ậ
                case 0x0103:
                    return 0x1EB7;  // ặ
                case 'e':
                    return 0x1EB9;  // ẹ
                case 0x00EA:
                    return 0x1EC7;  // ệ
                case 'i':
                    return 0x1ECB;  // ị
                case 'o':
                    return 0x1ECD;  // ọ
                case 0x00F4:
                    return 0x1ED9;  // ộ
                case 0x01A1:
                    return 0x1EE3;  // ợ
                case 'u':
                    return 0x1EE5;  // ụ
                case 0x01B0:
                    return 0x1EF1;  // ự
                case 'y':
                    return 0x1EF5;  // ỵ
                default:
                    return 0;
            }
        case 0x0326:  // comma below (Romanian)
            switch (base_low) {
                case 's':
                    return 0x0219;  // ș
                case 't':
                    return 0x021B;  // ț
                default:
                    return 0;
            }
        case 0x0327:  // cedilla
            switch (base_low) {
                case 'c':
                    return 0x00E7;  // ç
                case 'g':
                    return 0x0123;  // ģ
                case 'k':
                    return 0x0137;  // ķ
                case 'l':
                    return 0x013C;  // ļ
                case 'n':
                    return 0x0146;  // ņ
                case 's':
                    return 0x015F;  // ş
                case 't':
                    return 0x0163;  // ţ
                default:
                    return 0;
            }
        case 0x0328:  // ogonek
            switch (base_low) {
                case 'a':
                    return 0x0105;  // ą
                case 'e':
                    return 0x0119;  // ę
                case 'i':
                    return 0x012F;  // į
                case 'u':
                    return 0x0173;  // ų
                default:
                    return 0;
            }
        default:
            return 0;
    }
}

std::uint32_t compose_cyrillic_nfd(std::uint32_t base_low, std::uint32_t mark) noexcept {
    if (mark == 0x0306) {
        if (base_low == 0x0438) {
            return 0x0439;  // и + U+0306 -> й
        }
        if (base_low == 0x0443) {
            return 0x045E;  // у + U+0306 -> ў
        }
    } else if (mark == 0x0308) {
        if (base_low == 0x0435) {
            return 0x0451;  // е + U+0308 -> ё
        }
        if (base_low == 0x0456) {
            return 0x0457;  // і + U+0308 -> ї
        }
    }
    return 0;
}

std::uint32_t to_lower_cyrillic(std::uint32_t cp) noexcept {
    if (cp >= 0x0410 && cp <= 0x042F) {
        return cp + 0x20;  // А-Я -> а-я
    }
    if (cp >= 0x0400 && cp <= 0x040F) {
        return cp + 0x50;  // Ѐ-Џ (incl. Ё, Є, І, Ї, Ј, Ў, Џ) -> ѐ-џ
    }
    if (cp == 0x0490) {
        return 0x0491;  // Ґ -> ґ
    }
    return cp;
}

bool is_cyrillic_other_specific(std::uint32_t low) noexcept {
    // Serbian / Macedonian / Belarusian / Extended Cyrillic letters not used in ru/uk.
    if (low == 0x0452 || low == 0x0453 || low == 0x0455 || low == 0x0458 || low == 0x0459 ||
        low == 0x045A || low == 0x045B || low == 0x045C || low == 0x045E || low == 0x045F) {
        return true;
    }
    return low >= 0x0460 && low <= 0x04FF && low != 0x0490 && low != 0x0491;
}

bool is_arabic_diacritic_or_tatweel(std::uint32_t cp) noexcept {
    return (cp >= 0x064B && cp <= 0x065F) || cp == 0x0640 || cp == 0x0670;
}

bool is_arabic_standard_letter(std::uint32_t cp) noexcept {
    return (cp >= 0x0621 && cp <= 0x063A) || (cp >= 0x0641 && cp <= 0x064A) || cp == 0x0671;
}

bool is_arabic_extended_letter(std::uint32_t cp) noexcept {
    // Extended Arabic-script letters used by Persian, Urdu, Pashto, Kurdish, Sindhi, Uyghur, etc.
    return (cp >= 0x0672 && cp <= 0x06D5) || cp == 0x06EE || cp == 0x06EF ||
           (cp >= 0x06FA && cp <= 0x06FC) || cp == 0x06FF || (cp >= 0x0750 && cp <= 0x077F);
}

bool is_devanagari_combining_mark(std::uint32_t cp) noexcept {
    return (cp >= 0x0900 && cp <= 0x0903) || (cp >= 0x093A && cp <= 0x094F) ||
           (cp >= 0x0951 && cp <= 0x0957) || (cp >= 0x0962 && cp <= 0x0963);
}

bool is_devanagari_non_hindi_specific(std::uint32_t cp) noexcept {
    // Marathi/Konkani/Vedic ळ (U+0933), ऴ (U+0934), and Sindhi/Kashmiri Devanagari extensions.
    return cp == 0x0933 || cp == 0x0934 || cp == 0x0972 || (cp >= 0x0973 && cp <= 0x0977) ||
           (cp >= 0x097B && cp <= 0x097F);
}

bool is_other_script_letter(std::uint32_t cp) noexcept {
    // Unsupported non-ASCII alphabetic/abugida/syllabic scripts (Armenian, Syriac/Thaana/NKo,
    // Indic scripts beyond Devanagari, Lao, Tibetan, Myanmar, Georgian, Ethiopic, Cherokee,
    // Canadian Aboriginal, Khmer, Mongolian, etc.) so sentences in unsupported scripts containing
    // an English word never receive false 1.0 confidence for English.
    if ((cp >= 0x0531 && cp <= 0x0556) || (cp >= 0x0560 && cp <= 0x0588)) {
        return true;  // Armenian
    }
    if ((cp >= 0x0700 && cp <= 0x074F) || (cp >= 0x0780 && cp <= 0x08FF)) {
        return true;  // Syriac, Thaana, NKo, Samaritan, Mandaic, Arabic Extended-A/B
    }
    if (cp >= 0x0980 && cp <= 0x0DFF) {
        return true;  // Bengali, Gurmukhi, Gujarati, Oriya, Tamil, Telugu, Kannada, Malayalam,
                      // Sinhala
    }
    if (cp >= 0x0E80 && cp <= 0x10FF) {
        return true;  // Lao, Tibetan, Myanmar, Georgian
    }
    if ((cp >= 0x1200 && cp <= 0x137F) || (cp >= 0x13A0 && cp <= 0x18AF)) {
        return true;  // Ethiopic, Cherokee, UCAS, Ogham, Runic, Khmer, Mongolian
    }
    if ((cp >= 0x1C90 && cp <= 0x1CBF) || (cp >= 0x2D00 && cp <= 0x2D2F)) {
        return true;  // Georgian Extended / Supplement
    }
    return false;
}

bool is_devanagari_hindi_nukta(std::uint32_t cp) noexcept {
    // Nukta (U+093C) and precomposed nukta consonants (क़, ख़, ग़, ज़, ड़, ढ़, फ़) typical of Hindi.
    return cp == 0x093C || (cp >= 0x0958 && cp <= 0x095F);
}

bool has_arabic_definite_prefix(std::string_view word) noexcept {
    // Minimum 4 Arabic letters (8 UTF-8 bytes) to avoid short false positives.
    if (word.size() < 8) {
        return false;
    }
    return word.starts_with("ال") || word.starts_with("بال") || word.starts_with("وال") ||
           word.starts_with("فال") || word.starts_with("كال") || word.starts_with("لل");
}

bool has_russian_suffix(std::string_view word) noexcept {
    // Infinitive -ть / reflexive -ться / imperative -ьте / -ите, adjective/noun endings absent
    // from Ukrainian (-ти), Belarusian (-ць), Bulgarian, and Serbian.
    if (word.size() < 8) {  // >= 4 Cyrillic characters
        return false;
    }
    return word.ends_with("ть") || word.ends_with("ться") || word.ends_with("ьте") ||
           word.ends_with("ость") || word.ends_with("ого") || word.ends_with("его") ||
           word.ends_with("ить") || word.ends_with("ать") || word.ends_with("ять") ||
           word.ends_with("еть") || word.ends_with("ите") || word.ends_with("ний") ||
           word.ends_with("ное") || word.ends_with("ние") || word.ends_with("кий");
}

bool has_ukrainian_suffix(std::string_view word) noexcept {
    if (word.size() < 8) {
        return false;
    }
    return word.ends_with("ння") || word.ends_with("ття") || word.ends_with("ський") ||
           word.ends_with("ська") || word.ends_with("ське") || word.ends_with("цький") ||
           word.ends_with("ої") || word.ends_with("ії");
}

bool has_hindi_suffix(std::string_view word) noexcept {
    // Hindi plural/imperative nasalized -ें (U+0947 U+0902) or -ों (U+094B U+0902).
    if (word.size() < 9) {
        return false;
    }
    return word.ends_with("ें") || word.ends_with("ों") || word.ends_with("ना") ||
           word.ends_with("कर");
}

std::string_view base_language_subtag(std::string_view tag) noexcept {
    const std::size_t dash = tag.find('-');
    return dash == std::string_view::npos ? tag : tag.substr(0, dash);
}

struct WordLexicon {
    std::string_view lang;
    std::unordered_set<std::string_view> strong_words;
    std::unordered_set<std::string_view> common_words;
    std::vector<std::string_view> ngrams;
};

const std::vector<WordLexicon>& latin_lexicons() {
    static const std::vector<WordLexicon> kLexicons = {
        {
            "en",
            {"the",    "and",     "this",    "that",  "with",   "from",    "have",    "they",
             "would",  "there",   "their",   "what",  "which",  "about",   "hello",   "world",
             "please", "thank",   "thanks",  "where", "when",   "because", "through", "should",
             "could",  "between", "welcome", "good",  "morning"},
            {"is",   "are",  "was",  "were", "for",  "not",    "you",  "your",
             "but",  "can",  "will", "all",  "one",  "out",    "who",  "how",
             "our",  "into", "has",  "had",  "been", "more",   "than", "some",
             "time", "very", "just", "know", "take", "people", "year"},
            {"th", "wh", "sh", "ing", "tion", "ght", "ould"},
        },
        {
            "pl",
            {"jest",     "się",      "oraz",     "przez",      "tylko",  "bardzo", "cześć",
             "dziękuję", "proszę",   "dzień",    "dobry",      "tutaj",  "teraz",  "gdzie",
             "kiedy",    "ponieważ", "wszystko", "można",      "będzie", "które",  "który",
             "która",    "również",  "język",    "tłumaczenie"},
            {"nie", "czy", "dla", "ale", "jak", "tak", "ten", "tym",  "tego", "jako", "jego",
             "jej", "ich", "nam", "was", "nas", "już", "też", "przy", "nad",  "pod",  "przed",
             "bez", "od",  "do",  "na",  "ze",  "że",  "to",  "co",   "po",   "za"},
            {"sz", "cz", "rz", "dz", "ść", "ów", "ię", "nie"},
        },
        {
            "de",
            {"der",   "die",   "das",   "und",    "nicht", "eine",    "einen",
             "einem", "einer", "ist",   "sind",   "haben", "wird",    "werden",
             "oder",  "aber",  "auch",  "noch",   "nach",  "über",    "hallo",
             "danke", "bitte", "guten", "morgen", "welt",  "deutsch", "sehr"},
            {"ich",  "sie",  "wir",  "ihr",   "ein", "mit", "von", "für", "auf",
             "aus",  "bei",  "den",  "dem",   "des", "als", "wie", "nur", "schon",
             "wenn", "kann", "dass", "durch", "zum", "zur", "was", "wer", "hier"},
            {"sch", "ch", "ck", "tz", "ung", "ich", "ein", "eit"},
        },
        {
            "fr",
            {"les",   "des",   "une",      "dans",  "pour",  "avec", "vous",  "nous",    "mais",
             "comme", "plus",  "tout",     "cette", "sont",  "être", "avoir", "bonjour", "merci",
             "salut", "monde", "français", "très",  "aussi", "fait", "bien",  "quoi",    "où"},
            {"le",    "la",   "un",   "et",   "est",   "pas",  "que",  "qui", "sur",  "par",
             "aux",   "ces",  "ses",  "son",  "mon",   "ton",  "nos",  "vos", "elle", "ils",
             "elles", "peut", "sans", "sous", "entre", "vers", "chez", "donc"},
            {"eau", "oux", "ion", "que", "ent", "ais", "ait", "eur"},
        },
        {
            "es",
            {"los",  "las",   "para",    "como",   "pero",  "más",    "este", "esta",    "esto",
             "todo", "todos", "también", "cuando", "donde", "porque", "hola", "gracias", "buenos",
             "días", "mundo", "español", "está",   "están", "muy",    "bien", "hacer"},
            {"el",    "la",    "un",     "una",   "que", "de",  "en",  "por",   "con",   "del",
             "al",    "es",    "son",    "fue",   "ser", "hay", "sin", "sobre", "entre", "hasta",
             "desde", "tiene", "tienen", "puede", "sus", "nos", "ese", "esa"},
            {"ción", "ll", "rr", "ado", "que", "est", "ndo", "dad"},
        },
        {
            "it",
            {"gli",    "della",  "delle",      "degli", "nella",    "nelle",  "sono",
             "questo", "questa", "anche",      "come",  "molto",    "tutto",  "tutti",
             "ciao",   "grazie", "buongiorno", "mondo", "italiano", "perché", "quando",
             "dove",   "sempre", "essere",     "avere"},
            {"il",  "lo",  "la",  "le",  "un",  "una", "che",  "non", "per", "con",
             "del", "nel", "sul", "dal", "tra", "fra", "più",  "suo", "sua", "loro",
             "noi", "voi", "cui", "poi", "già", "qui", "solo", "bene"},
            {"gli", "gn", "zz", "zione", "che", "tti", "ell", "are"},
        },
        {
            "pt",
            {"não",   "para",     "mais",     "como",   "você",      "vocês", "está",
             "estão", "são",      "muito",    "também", "quando",    "onde",  "porque",
             "olá",   "obrigado", "obrigada", "mundo",  "português", "tudo",  "bem",
             "isso",  "este",     "esta",     "fazer",  "pode"},
            {"o",    "os",   "as",  "um",  "uma",  "que",  "de",  "do",  "da",  "dos", "das",
             "em",   "no",   "na",  "nos", "nas",  "por",  "com", "sem", "mas", "seu", "sua",
             "seus", "suas", "ele", "ela", "eles", "elas", "foi", "ser", "tem"},
            {"nh", "lh", "ção", "ões", "que", "com", "nte", "ado"},
        },
    };
    return kLexicons;
}

const std::unordered_set<std::string_view>& other_latin_words() {
    static const std::unordered_set<std::string_view> kWords = {
        // Swedish / Norwegian / Danish
        "och",
        "det",
        "är",
        "för",
        "att",
        "jag",
        "inte",
        "har",
        "med",
        "här",
        "hur",
        "bra",
        "mår",
        "morgon",
        "översättning",
        "tack",
        "hej",
        "ikke",
        "jeg",
        "hvordan",
        "oversættelse",
        "oversettelse",
        "veldig",
        // Dutch
        "het",
        "een",
        "van",
        "voor",
        "niet",
        "dat",
        "zijn",
        "naar",
        "ook",
        "maar",
        "goede",
        "goedemorgen",
        "dank",
        "bedankt",
        "welkom",
        "vertaling",
        "deze",
        "dit",
        "wat",
        "hoe",
        "jij",
        "wij",
        "jullie",
        "hebben",
        "wordt",
        "hulp",
        "uw",
        // Turkish
        "bir",
        "bu",
        "için",
        "çok",
        "değil",
        "merhaba",
        "dünya",
        "teşekkür",
        "nasıl",
        "nasılsınız",
        "güzel",
        "çeviri",
        "türkçe",
        "evet",
        "hayır",
        "lütfen",
        "günaydın",
        // Czech / Slovak
        "jsou",
        "jsem",
        "není",
        "dobrý",
        "děkuji",
        "prosím",
        "překlad",
        "máte",
        "tady",
        "také",
        "hodně",
        "velmi",
        "ahoj",
        "český",
        "slovenský",
        "ďakujem",
        "preklad",
        "veľmi",
        // Hungarian
        "hogy",
        "nem",
        "egy",
        "vagy",
        "csak",
        "nagyon",
        "köszönöm",
        "szépen",
        "reggelt",
        "kívánok",
        "magyar",
        "jó",
        "szia",
        "fordítás",
        "igen",
        "kérem",
        // Finnish
        "hei",
        "kiitos",
        "hyvää",
        "huomenta",
        "tämä",
        "että",
        "mutta",
        "myös",
        "suomi",
        "käännös",
        "hyvä",
        // Romanian
        "sunt",
        "pentru",
        "mulțumesc",
        "bună",
        "dimineața",
        "română",
        "traducere",
    };
    return kWords;
}

struct SharedScriptLexicons {
    std::unordered_set<std::string_view> ru_strong;
    std::unordered_set<std::string_view> ru_common;
    std::unordered_set<std::string_view> uk_strong;
    std::unordered_set<std::string_view> uk_common;
    std::unordered_set<std::string_view> other_cyrillic;
    std::unordered_set<std::string_view> ar_words;
    std::unordered_set<std::string_view> other_arabic;
    std::unordered_set<std::string_view> hi_words;
    std::unordered_set<std::string_view> other_devanagari;
};

const SharedScriptLexicons& shared_script_lexicons() {
    static const SharedScriptLexicons kLexicons = {
        // ru_strong
        {"это",     "привет",     "дела",         "русский",  "язык",       "что",     "для",
         "но",      "она",        "они",          "все",      "всё",        "только",  "очень",
         "спасибо", "пожалуйста", "здравствуйте", "добрый",   "день",       "утро",    "перевод",
         "есть",    "будет",      "если",         "когда",    "где",        "потому",  "через",
         "можно",   "нужно",      "здесь",        "сейчас",   "его",        "её",      "их",
         "этот",    "эта",        "эти",          "который",  "которая",    "которые", "уже",
         "ещё",     "еще",        "тоже",         "нет",      "между",      "после",   "перед",
         "было",    "были",       "был",          "была",     "быть",       "при",     "меня",
         "тебя",    "мне",        "тебе",         "кто",      "чем",        "кем",     "чтобы",
         "просто",  "время",      "хорошо",       "сегодня",  "завтра",     "вчера",   "человек",
         "люди",    "слово",      "слова",        "работа",   "город",      "дом",     "страна",
         "жизнь",   "год",        "настройки",    "загрузка", "обновление", "система", "системы",
         "серверу", "успешно"},
        // ru_common
        {"как", "мы", "вы", "он", "наш", "ваш", "мир", "так", "или"},
        // uk_strong
        {"привіт",   "як",     "це",    "українська", "мова",   "та",    "що",     "від",
         "але",      "або",    "чи",    "він",        "вона",   "вони",  "всі",    "тільки",
         "дуже",     "дякую",  "будь",  "ласка",      "добрий", "ранок", "світ",   "переклад",
         "бути",     "є",      "буде",  "якщо",       "коли",   "де",    "тому",   "потрібно",
         "зараз",    "його",   "її",    "їх",         "цей",    "ця",    "ці",     "який",
         "яка",      "які",    "вже",   "ще",         "також",  "ні",    "між",    "після",
         "справи",   "твої",   "мене",  "тебе",       "мені",   "тобі",  "щоб",    "добре",
         "сьогодні", "завтра", "вчора", "людина",     "люди",   "місто", "країна", "життя",
         "рік"},
        // uk_common
        {"ми", "ви", "для", "про", "день", "все", "так", "тут", "можна", "через", "перед"},
        // other_cyrillic (Bulgarian, Serbian, Macedonian, Belarusian)
        {"това",   "съм",    "български",  "здравей", "здравейте",  "какво",  "защо",   "когато",
         "къде",   "където", "много",      "добър",   "благодаря",  "моля",   "превод", "език",
         "които",  "която",  "който",      "него",    "нея",        "тях",    "ние",    "вие",
         "той",    "тя",     "те",         "има",     "няма",       "може",   "трябва", "също",
         "още",    "вече",   "само",       "тук",     "сега",       "през",   "срещу",  "защото",
         "ако",    "че",     "е",          "са",      "беше",       "бяха",   "ще",     "със",
         "във",    "здраво", "ово",        "српски",  "македонски", "језик",  "јазик",  "је",
         "су",     "сам",    "си",         "смо",     "сте",        "није",   "нису",   "данас",
         "хвала",  "молим",  "добар",      "дан",     "добро",      "јутро",  "зашто",  "када",
         "који",   "која",   "које",       "овај",    "ова",        "тако",   "веома",  "овде",
         "сада",   "треба",  "бити",       "нема",    "јер",        "али",    "тоа",    "дека",
         "што",    "како",   "прывітанне", "гэта",    "беларуская", "дзякуй", "калі",   "добра",
         "вельмі", "толькі", "цяпер",      "таму",    "альбо",      "які",    "якая",   "якія",
         "яго",    "яе",     "гэты",       "гэтая",   "гэтыя",      "будзе",  "трэба",  "ёсць",
         "справы"},
        // ar_words (Arabic)
        {"مرحبا",   "أهلا",   "اهلا",  "شكرا",  "السلام",  "عليكم",   "صباح",    "مساء", "الخير",
         "بالعالم", "العالم", "عربي",  "عربية", "العربية", "الترجمة", "ترجمة",   "هذا",  "هذه",
         "هؤلاء",   "ذلك",    "تلك",   "الذي",  "التي",    "الذين",   "في",      "على",  "إلى",
         "الى",     "عن",     "مع",    "أن",    "إن",      "لا",      "ما",      "لم",   "لن",
         "قد",      "كان",    "كانت",  "يكون",  "تكون",    "ليس",     "هو",      "هي",   "هم",
         "نحن",     "أنت",    "أنتم",  "أنا",   "انا",     "كيف",     "أين",     "متى",  "لماذا",
         "ماذا",    "هل",     "نعم",   "لكن",   "أو",      "ثم",      "حتى",     "عند",  "بين",
         "بعد",     "قبل",    "كل",    "بعض",   "جدا",     "كثير",    "هنا",     "الآن", "اليوم",
         "جديد",    "جيد",    "نص",    "لغة",   "تحديث",   "تشغيل",   "إعدادات", "نظام", "حفظ",
         "مؤقتا",   "متوقف",  "اتصال", "ملف"},
        // other_arabic (Persian, Urdu)
        {"است",  "هست",   "هستم",  "هستید", "هستند", "بود",   "شد",    "شود",   "این",   "آن",
         "برای", "شما",   "خیلی",  "خوب",   "بسیار", "چطور",  "کجا",   "چرا",   "خدا",   "ممنون",
         "لطفا", "فارسی", "ایران", "تهران", "در",    "از",    "به",    "که",    "با",    "را",
         "می",   "نمی",   "هم",    "یا",    "اما",   "ولی",   "اگر",   "چون",   "مثل",   "روی",
         "زیر",  "پیش",   "پس",    "دیگر",  "همه",   "هیچ",   "اینجا", "آنجا",  "امروز", "فردا",
         "خانه", "مردم",  "زبان",  "ترجمه", "براي",  "فارسي", "خوبي",  "ہے",    "ہیں",   "تھا",
         "تھی",  "تھے",   "اور",   "میں",   "آپ",    "تم",    "ہم",    "وہ",    "یہ",    "کے",
         "کی",   "کا",    "کو",    "سے",    "پر",    "نے",    "بھی",   "تو",    "ہی",    "نہیں",
         "کیا",  "کیوں",  "کیسے",  "کہاں",  "کب",    "بہت",   "اچھا",  "شکریہ", "اردو",  "پاکستان",
         "دنیا", "ترجمہ", "کرنا",  "کرتے",  "ہوتا",  "رہا",   "گیا"},
        // hi_words (Hindi)
        {"है",      "हैं",     "हूँ",     "हूं",    "था",    "थी",    "थे",   "का",  "की",   "के",
         "में",      "से",     "पर",    "ने",    "और",    "लेकिन",  "यह",  "वह",  "ये",    "वे",
         "मैं",      "तुम",    "आप",    "क्या",  "क्यों",   "कैसे",    "कहाँ", "कब",  "नहीं",  "भी",
         "करना",   "करते",   "करता",  "करती", "होता",  "होती",  "होते", "रहा", "रही",  "रहे",
         "गया",    "गई",    "गए",    "इस",   "उस",    "लिए",   "साथ", "बहुत", "अच्छा", "धन्यवाद",
         "हिंदी",   "हिन्दी", "दुनिया", "कृपया", "अनुवाद", "मेरा",   "मेरी", "मेरे",  "आपका", "आपकी",
         "तुम्हारा", "हमें",    "मुझे",    "तुम्हें",  "उनका",  "हमारा", "यहाँ", "वहाँ", "नया",  "खेल",
         "बाहर",   "ताकि",  "बेहतर",  "आगे"},
        // other_devanagari (Marathi, Nepali, Sanskrit)
        {"आहे",    "आहेत",   "आहोत",    "तुम्ही",   "मी",     "आम्ही",    "आणि",   "पण",    "नाही",
         "नाहीत", "कसे",    "कसा",     "कशी",    "काय",    "कुठे",      "केव्हा",  "हा",    "हे",
         "ती",    "ते",     "त्या",     "माझे",    "माझा",   "माझी",    "तुमचे",   "आमचे",   "नमस्कार",
         "मराठी", "मजकूर",  "भाषेतील",  "आभार",   "झाले",    "करतो",    "करा",   "येथे",    "तिथे",
         "खूप",    "छान",   "साठी",    "मध्ये",    "पासून",   "वर",      "पर्यंत",  "छ",     "छन्",
         "छु",     "छौ",    "छौं",      "छैन",     "छैनन्",    "हो",      "हुन्",    "यो",    "त्यो",
         "यी",    "तपाईं",  "तपाईंलाई", "तपाईंको", "म",      "हामी",    "तिमी",  "उनी",   "र",
         "तर",    "पनि",   "मा",      "ले",      "बाट",    "लागि",    "सँग",    "कस्तो",  "कति",
         "किन",   "कहिले",  "नेपाली",   "नेपाल",   "धन्यबाद", "गर्न",     "गर्नु",   "गर्छ",   "गर्छन्",
         "भयो",   "भए",    "थियो",    "थिए",    "भने",     "अनि",     "राम्रो", "धेरै",    "मेरो",
         "हाम्रो", "तपाईँ",  "अहम्",     "अहं",     "अस्ति",   "सन्ति",    "भवति",  "भवन्ति", "गच्छति",
         "पठति",  "पठामि", "तथा",     "एव",     "इति",    "च",       "तु",     "न",     "सः",
         "सा",    "तत्",    "एतत्",     "इदम्",    "किम्",    "कुत्र",     "कदा",   "कथम्",   "संस्कृतम्",
         "संस्कृतं",  "संस्कृत",  "सत्यमेव",   "जयते",    "नमः",    "धन्यवादः", "अद्य",   "अत्र",   "तत्र",
         "सर्वम्",  "यदा",   "तदा",     "यदि",    "तर्हि"},
    };
    return kLexicons;
}

}  // namespace

Result<LanguageDetectionResult> HeuristicLanguageDetector::detect(
    std::string_view text, const LanguageDetectionOptions& options) const {
    if (!is_valid_utf8(text)) {
        return TranslationError{TranslationErrorCode::invalid_utf8,
                                "Input text for language detection is not valid UTF-8",
                                {}};
    }
    if (options.max_candidates == 0 || std::isnan(options.min_confidence) ||
        options.min_confidence < 0.0f || options.min_confidence > 1.0f) {
        return TranslationError{
            TranslationErrorCode::invalid_argument, "Invalid language detection options", {}};
    }

    // Normalize optional allowed_languages whitelist.
    std::vector<LanguageTag> allowed_normalized;
    allowed_normalized.reserve(options.allowed_languages.size());
    for (const auto& tag : options.allowed_languages) {
        auto norm = normalize_language_tag(tag);
        if (!norm) {
            return std::move(norm).error();
        }
        allowed_normalized.push_back(std::move(norm).value());
    }

    std::size_t latin_count = 0;
    std::size_t other_latin_specific = 0;
    std::size_t cyrillic_count = 0;
    std::size_t uk_exclusive = 0;
    std::size_t cyrillic_i = 0;
    std::size_t cyrillic_ru_be = 0;
    std::size_t cyrillic_other_specific = 0;
    std::size_t greek_count = 0;
    std::size_t arabic_count = 0;
    std::size_t arabic_ta_marbuta = 0;
    std::size_t arabic_hamza_forms = 0;
    std::size_t arabic_other_specific = 0;
    std::size_t hebrew_count = 0;
    std::size_t devanagari_count = 0;
    std::size_t devanagari_hindi_nukta = 0;
    std::size_t devanagari_other_specific = 0;
    std::size_t thai_count = 0;
    std::size_t hangul_count = 0;
    std::size_t kana_count = 0;
    std::size_t han_count = 0;
    std::size_t other_script_count = 0;

    std::unordered_map<std::string_view, double> scores;
    std::vector<std::string> latin_words;
    std::string current_latin_word;
    std::vector<std::string> cyrillic_words;
    std::string current_cyrillic_word;
    std::vector<std::string> arabic_words;
    std::string current_arabic_word;
    std::vector<std::string> devanagari_words;
    std::string current_devanagari_word;

    bool has_pending_latin = false;
    std::uint32_t pending_latin_cp = 0;
    bool pending_latin_was_upper_i = false;
    bool pending_latin_uncomposed_mark = false;
    bool has_pending_cyrillic = false;
    std::uint32_t pending_cyrillic_cp = 0;

    auto commit_pending_latin = [&]() {
        if (!has_pending_latin) {
            return;
        }
        const std::uint32_t low = pending_latin_cp;
        const bool extra_mark = pending_latin_uncomposed_mark;
        has_pending_latin = false;
        pending_latin_was_upper_i = false;
        pending_latin_uncomposed_mark = false;
        append_utf8(current_latin_word, low);
        if (is_other_latin_specific(low) || extra_mark) {
            ++other_latin_specific;
            return;
        }
        switch (low) {
            case 0x0105:  // ą
            case 0x0107:  // ć
            case 0x0119:  // ę
            case 0x0142:  // ł
            case 0x0144:  // ń
            case 0x015B:  // ś
            case 0x017A:  // ź
            case 0x017C:  // ż
                scores["pl"] += 4.5;
                break;
            case 0x00DF:  // ß
                scores["de"] += 5.5;
                break;
            case 0x00E4:  // ä
            case 0x00F6:  // ö
                scores["de"] += 3.0;
                break;
            case 0x00FC:  // ü
                scores["de"] += 2.8;
                scores["es"] += 0.4;
                break;
            case 0x00F1:  // ñ
                scores["es"] += 5.5;
                break;
            case 0x00E3:  // ã
            case 0x00F5:  // õ
                scores["pt"] += 5.5;
                break;
            case 0x0153:  // œ
                scores["fr"] += 5.5;
                break;
            case 0x00E7:  // ç
                scores["fr"] += 1.8;
                scores["pt"] += 1.8;
                break;
            case 0x00E8:  // è
                scores["fr"] += 2.0;
                scores["it"] += 2.0;
                break;
            case 0x00EC:  // ì
            case 0x00F2:  // ò
                scores["it"] += 3.5;
                break;
            case 0x00E0:  // à
            case 0x00F9:  // ù
                scores["fr"] += 1.5;
                scores["it"] += 1.5;
                break;
            case 0x00EA:  // ê
            case 0x00E2:  // â
            case 0x00F4:  // ô
                scores["fr"] += 1.8;
                scores["pt"] += 1.8;
                break;
            case 0x00EB:  // ë
            case 0x00EF:  // ï
            case 0x00EE:  // î
            case 0x00FB:  // û
                scores["fr"] += 2.5;
                break;
            case 0x00E9:  // é
                scores["fr"] += 1.4;
                scores["es"] += 0.7;
                scores["pt"] += 0.7;
                scores["it"] += 0.5;
                break;
            case 0x00F3:  // ó
                scores["pl"] += 1.2;
                scores["es"] += 1.2;
                scores["pt"] += 0.8;
                break;
            case 0x00E1:  // á
            case 0x00ED:  // í
            case 0x00FA:  // ú
                scores["es"] += 1.0;
                scores["pt"] += 1.0;
                break;
            default:
                break;
        }
    };

    auto commit_pending_cyrillic = [&]() {
        if (!has_pending_cyrillic) {
            return;
        }
        const std::uint32_t low = pending_cyrillic_cp;
        has_pending_cyrillic = false;
        append_utf8(current_cyrillic_word, low);
        if (low == 0x0454 || low == 0x0457 || low == 0x0491) {
            ++uk_exclusive;
        } else if (low == 0x0456) {
            ++cyrillic_i;
        } else if (low == 0x044B || low == 0x044D || low == 0x0451) {
            ++cyrillic_ru_be;
        } else if (is_cyrillic_other_specific(low)) {
            ++cyrillic_other_specific;
        }
    };

    auto flush_word = [](std::string& cur, std::vector<std::string>& out) {
        if (!cur.empty()) {
            out.push_back(std::move(cur));
            cur.clear();
        }
    };
    auto flush_latin = [&]() {
        commit_pending_latin();
        flush_word(current_latin_word, latin_words);
    };
    auto flush_cyrillic = [&]() {
        commit_pending_cyrillic();
        flush_word(current_cyrillic_word, cyrillic_words);
    };
    auto flush_all_words = [&]() {
        flush_latin();
        flush_cyrillic();
        flush_word(current_arabic_word, arabic_words);
        flush_word(current_devanagari_word, devanagari_words);
    };

    constexpr std::size_t kMaxSampleBytes = 32U * 1024U;
    const std::size_t scan_limit = std::min(text.size(), kMaxSampleBytes);

    std::size_t i = 0;
    while (i < scan_limit) {
        const std::uint32_t cp = next_codepoint(text, i);

        // Spanish inverted punctuation is a strong signal even outside letters.
        if (cp == 0x00BF || cp == 0x00A1) {  // ¿ ¡
            scores["es"] += 5.0;
            flush_all_words();
            continue;
        }

        // Compose NFD combining diacritics with the preceding Latin or Cyrillic letter instead of
        // breaking words mid-token (e.g. macOS/iOS NFD text).
        if (is_combining_diacritic(cp)) {
            if (has_pending_latin) {
                const std::uint32_t composed =
                    compose_latin_nfd(pending_latin_cp, pending_latin_was_upper_i, cp);
                if (composed != 0) {
                    pending_latin_cp = composed;
                    pending_latin_was_upper_i = false;
                } else {
                    pending_latin_uncomposed_mark = true;
                }
                continue;
            }
            if (has_pending_cyrillic) {
                const std::uint32_t composed = compose_cyrillic_nfd(pending_cyrillic_cp, cp);
                if (composed != 0) {
                    pending_cyrillic_cp = composed;
                }
                continue;
            }
            continue;
        }

        if (is_latin_letter(cp)) {
            flush_cyrillic();
            flush_word(current_arabic_word, arabic_words);
            flush_word(current_devanagari_word, devanagari_words);
            commit_pending_latin();
            ++latin_count;
            pending_latin_cp = to_lower_latin(cp);
            pending_latin_was_upper_i = (cp == 'I');
            has_pending_latin = true;
            continue;
        }

        flush_latin();

        if (cp >= 0x0400 && cp <= 0x04FF) {
            flush_word(current_arabic_word, arabic_words);
            flush_word(current_devanagari_word, devanagari_words);
            commit_pending_cyrillic();
            ++cyrillic_count;
            pending_cyrillic_cp = to_lower_cyrillic(cp);
            has_pending_cyrillic = true;
            continue;
        }

        if (is_arabic_diacritic_or_tatweel(cp)) {
            flush_cyrillic();
            flush_word(current_devanagari_word, devanagari_words);
            continue;
        }
        if (is_arabic_standard_letter(cp) || is_arabic_extended_letter(cp)) {
            flush_cyrillic();
            flush_word(current_devanagari_word, devanagari_words);
            ++arabic_count;
            append_utf8(current_arabic_word, cp);
            if (is_arabic_extended_letter(cp)) {
                ++arabic_other_specific;
            } else if (cp == 0x0629) {
                ++arabic_ta_marbuta;
            } else if (cp == 0x0623 || cp == 0x0624 || cp == 0x0625) {
                ++arabic_hamza_forms;
            }
            continue;
        }

        if (cp >= 0x0900 && cp <= 0x097F && !(cp >= 0x0964 && cp <= 0x0970)) {
            flush_cyrillic();
            flush_word(current_arabic_word, arabic_words);
            if (!is_devanagari_combining_mark(cp)) {
                ++devanagari_count;
            }
            append_utf8(current_devanagari_word, cp);
            if (is_devanagari_non_hindi_specific(cp)) {
                ++devanagari_other_specific;
            } else if (is_devanagari_hindi_nukta(cp)) {
                ++devanagari_hindi_nukta;
            }
            continue;
        }

        flush_cyrillic();
        flush_word(current_arabic_word, arabic_words);
        flush_word(current_devanagari_word, devanagari_words);

        if ((cp >= 0xAC00 && cp <= 0xD7AF) || (cp >= 0x1100 && cp <= 0x11FF) ||
            (cp >= 0x3130 && cp <= 0x318F)) {
            ++hangul_count;
        } else if ((cp >= 0x3040 && cp <= 0x309F) || (cp >= 0x30A0 && cp <= 0x30FF) ||
                   (cp >= 0xFF66 && cp <= 0xFF9D)) {
            ++kana_count;
        } else if ((cp >= 0x4E00 && cp <= 0x9FFF) || (cp >= 0x3400 && cp <= 0x4DBF) ||
                   (cp >= 0xF900 && cp <= 0xFAFF) || (cp >= 0x20000 && cp <= 0x2FA1F)) {
            ++han_count;
        } else if ((cp >= 0x0370 && cp <= 0x03FF) || (cp >= 0x1F00 && cp <= 0x1FFF)) {
            ++greek_count;
        } else if (cp >= 0x0590 && cp <= 0x05FF) {
            ++hebrew_count;
        } else if (cp >= 0x0E00 && cp <= 0x0E7F) {
            ++thai_count;
        } else if (is_other_script_letter(cp)) {
            ++other_script_count;
        }
    }
    flush_all_words();

    const std::size_t total_letters = latin_count + cyrillic_count + greek_count + arabic_count +
                                      hebrew_count + devanagari_count + thai_count + hangul_count +
                                      kana_count + han_count + other_script_count;
    if (total_letters == 0) {
        return LanguageDetectionResult{"und", 0.0f, false, {}};
    }

    // Tracks probability mass for unsupported languages sharing Cyrillic, Arabic, Devanagari, or
    // Latin scripts so script presence alone never inflates confidence to 1.0.
    double unattributed_score = 0.0;
    const auto& shared_lex = shared_script_lexicons();

    // Score non-Latin scripts
    if (hangul_count > 0) {
        scores["ko"] += static_cast<double>(hangul_count) * 3.0;
    }
    if (kana_count > 0 && han_count > 0) {
        // Proportionally weight Han characters so a single stray Kana in Chinese text
        // does not force Japanese with 1.0 confidence.
        const double total_cjk = static_cast<double>(kana_count + han_count);
        const double kana_ratio = static_cast<double>(kana_count) / total_cjk;
        scores["ja"] += static_cast<double>(kana_count) * 4.0 +
                        static_cast<double>(han_count) * 3.0 * std::min(1.0, kana_ratio * 4.0);
        scores["zh"] +=
            static_cast<double>(han_count) * 3.0 * std::max(0.0, 1.0 - kana_ratio * 4.0);
    } else if (kana_count > 0) {
        scores["ja"] += static_cast<double>(kana_count) * 3.5;
    } else if (han_count > 0) {
        scores["zh"] += static_cast<double>(han_count) * 3.0;
    }
    if (cyrillic_count > 0) {
        std::size_t ru_hard_sign = 0;
        std::size_t other_hard_sign = 0;
        double ru_evidence = 0.0;
        double uk_evidence = 0.0;
        double other_cyr_evidence = static_cast<double>(cyrillic_other_specific) * 7.0;

        for (const auto& word : cyrillic_words) {
            std::size_t wpos = 0;
            while (wpos < word.size()) {
                const std::uint32_t wcp = next_codepoint(word, wpos);
                if (wcp == 0x044A) {  // ъ
                    if (wpos < word.size()) {
                        std::size_t peek = wpos;
                        const std::uint32_t next_cp = next_codepoint(word, peek);
                        if (next_cp == 0x0435 || next_cp == 0x0451 || next_cp == 0x044E ||
                            next_cp == 0x044F) {
                            ++ru_hard_sign;
                        } else {
                            ++other_hard_sign;
                        }
                    } else {
                        ++other_hard_sign;
                    }
                }
            }
            if (shared_lex.ru_strong.contains(word)) {
                ru_evidence += 5.0;
            } else if (shared_lex.ru_common.contains(word)) {
                ru_evidence += 2.0;
            }
            if (shared_lex.uk_strong.contains(word)) {
                uk_evidence += 5.0;
            } else if (shared_lex.uk_common.contains(word)) {
                uk_evidence += 2.0;
            }
            if (shared_lex.other_cyrillic.contains(word)) {
                other_cyr_evidence += 5.5;
            }
        }
        other_cyr_evidence += static_cast<double>(other_hard_sign) * 5.0;

        const bool has_other_cyr_script = (cyrillic_other_specific > 0) || (other_hard_sign > 0);
        const bool mixed_belarusian_signature =
            !has_other_cyr_script && uk_exclusive == 0 && cyrillic_i > 0 && cyrillic_ru_be > 0;
        if (!has_other_cyr_script && !mixed_belarusian_signature) {
            for (const auto& word : cyrillic_words) {
                if (!shared_lex.other_cyrillic.contains(word)) {
                    if (has_russian_suffix(word)) {
                        ru_evidence += 2.2;
                    }
                    if (has_ukrainian_suffix(word)) {
                        uk_evidence += 2.5;
                    }
                }
            }
            ru_evidence += static_cast<double>(cyrillic_ru_be + ru_hard_sign) * 4.0;
            uk_evidence +=
                static_cast<double>(uk_exclusive) * 5.0 + static_cast<double>(cyrillic_i) * 3.5;
        } else if (mixed_belarusian_signature) {
            other_cyr_evidence += static_cast<double>(cyrillic_i + cyrillic_ru_be) * 4.0;
        } else {
            uk_evidence += static_cast<double>(uk_exclusive) * 4.5;
        }

        // Bounded script prior keeps neutral Cyrillic below 0.5 while preventing long domain/UI
        // Russian or Ukrainian texts with sparse stopwords from being overwhelmed by char count.
        const double cyr_base = std::min(static_cast<double>(cyrillic_count), 12.0);
        scores["ru"] += cyr_base * 0.35 + ru_evidence;
        scores["uk"] += cyr_base * 0.20 + uk_evidence;
        unattributed_score += cyr_base * 0.45 + other_cyr_evidence;
    }
    if (greek_count > 0) {
        scores["el"] += static_cast<double>(greek_count) * 3.0;
    }
    if (arabic_count > 0) {
        double ar_evidence = static_cast<double>(arabic_ta_marbuta) * 3.5;
        if (arabic_other_specific == 0) {
            ar_evidence += static_cast<double>(arabic_hamza_forms) * 2.5;
        }
        double other_ar_evidence = static_cast<double>(arabic_other_specific) * 7.0;
        for (const auto& word : arabic_words) {
            if (shared_lex.ar_words.contains(word)) {
                ar_evidence += 5.0;
            } else if (arabic_other_specific == 0 && has_arabic_definite_prefix(word)) {
                ar_evidence += 3.0;
            }
            if (shared_lex.other_arabic.contains(word)) {
                other_ar_evidence += 5.5;
            }
        }
        const double ar_base = std::min(static_cast<double>(arabic_count), 12.0);
        scores["ar"] += ar_base * 0.40 + ar_evidence;
        unattributed_score += ar_base * 0.60 + other_ar_evidence;
    }
    if (hebrew_count > 0) {
        scores["he"] += static_cast<double>(hebrew_count) * 3.0;
    }
    if (devanagari_count > 0) {
        double hi_evidence = static_cast<double>(devanagari_hindi_nukta) * 3.5;
        double other_dev_evidence = static_cast<double>(devanagari_other_specific) * 7.0;
        for (const auto& word : devanagari_words) {
            if (shared_lex.hi_words.contains(word)) {
                hi_evidence += 5.0;
            } else if (devanagari_other_specific == 0 &&
                       !shared_lex.other_devanagari.contains(word) && has_hindi_suffix(word)) {
                hi_evidence += 2.2;
            }
            if (shared_lex.other_devanagari.contains(word)) {
                other_dev_evidence += 5.5;
            }
        }
        const double dev_base = std::min(static_cast<double>(devanagari_count), 12.0);
        scores["hi"] += dev_base * 0.40 + hi_evidence;
        unattributed_score += dev_base * 0.60 + other_dev_evidence;
    }
    if (thai_count > 0) {
        scores["th"] += static_cast<double>(thai_count) * 3.0;
    }
    if (other_script_count > 0) {
        unattributed_score += static_cast<double>(other_script_count) * 3.0;
    }

    // Score Latin-script languages using words, n-grams, and non-supported Latin calibration
    if (latin_count > 0) {
        const auto& lexicons = latin_lexicons();
        const auto& other_words = other_latin_words();
        double other_latin_evidence = static_cast<double>(other_latin_specific) * 6.5;
        for (const auto& word : latin_words) {
            if (other_words.contains(word)) {
                other_latin_evidence += 5.0;
            }
            for (const auto& lex : lexicons) {
                if (lex.strong_words.contains(word)) {
                    scores[lex.lang] += 4.5;
                } else if (lex.common_words.contains(word)) {
                    scores[lex.lang] += 2.5;
                }
                for (std::string_view ng : lex.ngrams) {
                    if (word.find(ng) != std::string::npos) {
                        scores[lex.lang] += 0.9;
                    }
                }
            }
        }
        unattributed_score += other_latin_evidence;
    }

    // Compute total_score across all detected base languages plus unattributed shared-script mass
    // BEFORE filtering by allowed_languages so disallowed or unsupported languages cannot inflate
    // confidence to 1.0.
    double total_score = unattributed_score;
    for (const auto& [lang, score] : scores) {
        if (score > 0.0) {
            total_score += score;
        }
    }
    if (total_score <= 0.0) {
        return LanguageDetectionResult{"und", 0.0f, false, {}};
    }

    struct RankedEntry {
        LanguageTag tag;
        double score = 0.0;
        double base_score = 0.0;
    };

    // Filter against allowed_languages if specified, normalizing shared-base regional variants so
    // their combined confidence stays <= 1.0 and regional ties are detected cleanly.
    std::vector<RankedEntry> ranked;
    if (!allowed_normalized.empty()) {
        std::vector<LanguageTag> allowed_unique;
        allowed_unique.reserve(allowed_normalized.size());
        std::unordered_set<std::string> emitted_tags;
        std::unordered_map<std::string, std::size_t> base_counts;
        for (const auto& allowed : allowed_normalized) {
            if (emitted_tags.insert(allowed).second) {
                ++base_counts[std::string(base_language_subtag(allowed))];
                allowed_unique.push_back(allowed);
            }
        }
        for (const auto& allowed : allowed_unique) {
            double base_score = 0.0;
            const std::string_view base = base_language_subtag(allowed);
            const auto exact_it = scores.find(allowed);
            if (exact_it != scores.end()) {
                base_score = exact_it->second;
            } else {
                const auto base_it = scores.find(base);
                if (base_it != scores.end()) {
                    base_score = base_it->second;
                }
            }
            if (base_score > 0.0) {
                const std::size_t group_count = base_counts[std::string(base)];
                const double split_score =
                    base_score / static_cast<double>(std::max<std::size_t>(1, group_count));
                ranked.push_back(RankedEntry{allowed, split_score, base_score});
            }
        }
    } else {
        ranked.reserve(scores.size());
        for (const auto& [lang, score] : scores) {
            if (score > 0.0) {
                ranked.push_back(RankedEntry{std::string(lang), score, score});
            }
        }
    }

    if (ranked.empty()) {
        return LanguageDetectionResult{"und", 0.0f, false, {}};
    }

    if (!allowed_normalized.empty()) {
        std::stable_sort(ranked.begin(), ranked.end(),
                         [](const auto& a, const auto& b) { return a.score > b.score; });
    } else {
        std::sort(ranked.begin(), ranked.end(), [](const auto& a, const auto& b) {
            if (a.score != b.score) {
                return a.score > b.score;
            }
            return a.tag < b.tag;
        });
    }

    // Dampen confidence on very weak Latin evidence (e.g. a single ambiguous token) using the
    // pre-split base score so listing regional variants does not double-penalize evidence scaling.
    const double top_base_score = ranked.front().base_score;
    const bool non_latin_dominant = (total_letters - latin_count) > latin_count;
    const double evidence_scale = non_latin_dominant
                                      ? std::min(1.0, static_cast<double>(total_letters) / 2.0)
                                      : std::min(1.0, top_base_score / 4.0);

    constexpr double kTieEpsilon = 1e-9;
    const bool top_is_tied =
        ranked.size() >= 2 && (ranked[0].score - ranked[1].score) <= kTieEpsilon;

    std::vector<LanguageDetectionCandidate> candidates;
    const std::size_t limit = std::min(options.max_candidates, ranked.size());
    candidates.reserve(limit);
    for (std::size_t idx = 0; idx < limit; ++idx) {
        double conf = (ranked[idx].score / total_score) * evidence_scale;
        conf = std::clamp(conf, 0.0, 1.0);
        candidates.push_back(LanguageDetectionCandidate{ranked[idx].tag, static_cast<float>(conf)});
    }

    const LanguageDetectionCandidate& best = candidates.front();
    const bool reliable = !top_is_tied && (best.confidence >= options.min_confidence);
    return LanguageDetectionResult{
        best.language,
        best.confidence,
        reliable,
        std::move(candidates),
    };
}

}  // namespace breezly
