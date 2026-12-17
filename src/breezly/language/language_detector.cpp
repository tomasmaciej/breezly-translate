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
    switch (cp) {
        case 0x0104:
            return 0x0105;  // Ą -> ą
        case 0x0106:
            return 0x0107;  // Ć -> ć
        case 0x0118:
            return 0x0119;  // Ę -> ę
        case 0x0141:
            return 0x0142;  // Ł -> ł
        case 0x0143:
            return 0x0144;  // Ń -> ń
        case 0x015A:
            return 0x015B;  // Ś -> ś
        case 0x0179:
            return 0x017A;  // Ź -> ź
        case 0x017B:
            return 0x017C;  // Ż -> ż
        case 0x0152:
            return 0x0153;  // Œ -> œ
        case 0x0178:
            return 0x00FF;  // Ÿ -> ÿ
        case 0x1E9E:
            return 0x00DF;  // ẞ -> ß
        default:
            return cp;
    }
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
    std::size_t cyrillic_count = 0;
    std::size_t uk_specific = 0;
    std::size_t ru_specific = 0;
    std::size_t greek_count = 0;
    std::size_t arabic_count = 0;
    std::size_t hebrew_count = 0;
    std::size_t devanagari_count = 0;
    std::size_t thai_count = 0;
    std::size_t hangul_count = 0;
    std::size_t kana_count = 0;
    std::size_t han_count = 0;

    std::unordered_map<std::string_view, double> scores;
    std::vector<std::string> latin_words;
    std::string current_word;

    auto flush_word = [&]() {
        if (!current_word.empty()) {
            latin_words.push_back(std::move(current_word));
            current_word.clear();
        }
    };

    constexpr std::size_t kMaxSampleBytes = 32 * 1024;
    const std::size_t scan_limit = std::min(text.size(), kMaxSampleBytes);

    std::size_t i = 0;
    while (i < scan_limit) {
        const std::uint32_t cp = next_codepoint(text, i);

        // Spanish inverted punctuation is a strong signal even outside letters.
        if (cp == 0x00BF || cp == 0x00A1) {  // ¿ ¡
            scores["es"] += 5.0;
            flush_word();
            continue;
        }

        if (is_latin_letter(cp)) {
            ++latin_count;
            const std::uint32_t low = to_lower_latin(cp);
            append_utf8(current_word, low);

            // Diacritic weights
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
            continue;
        }

        flush_word();

        if ((cp >= 0xAC00 && cp <= 0xD7AF) || (cp >= 0x1100 && cp <= 0x11FF) ||
            (cp >= 0x3130 && cp <= 0x318F)) {
            ++hangul_count;
        } else if ((cp >= 0x3040 && cp <= 0x309F) || (cp >= 0x30A0 && cp <= 0x30FF)) {
            ++kana_count;
        } else if ((cp >= 0x4E00 && cp <= 0x9FFF) || (cp >= 0x3400 && cp <= 0x4DBF)) {
            ++han_count;
        } else if (cp >= 0x0400 && cp <= 0x04FF) {
            ++cyrillic_count;
            if (cp == 0x0454 || cp == 0x0404 || cp == 0x0456 || cp == 0x0406 || cp == 0x0457 ||
                cp == 0x0407 || cp == 0x0491 || cp == 0x0490) {
                ++uk_specific;
            } else if (cp == 0x044B || cp == 0x042B || cp == 0x044A || cp == 0x042A ||
                       cp == 0x044D || cp == 0x042D || cp == 0x0451 || cp == 0x0401) {
                ++ru_specific;
            }
        } else if (cp >= 0x0370 && cp <= 0x03FF) {
            ++greek_count;
        } else if (cp >= 0x0600 && cp <= 0x06FF) {
            ++arabic_count;
        } else if (cp >= 0x0590 && cp <= 0x05FF) {
            ++hebrew_count;
        } else if (cp >= 0x0900 && cp <= 0x097F) {
            ++devanagari_count;
        } else if (cp >= 0x0E00 && cp <= 0x0E7F) {
            ++thai_count;
        }
    }
    flush_word();

    const std::size_t total_letters = latin_count + cyrillic_count + greek_count + arabic_count +
                                      hebrew_count + devanagari_count + thai_count + hangul_count +
                                      kana_count + han_count;
    if (total_letters == 0) {
        return LanguageDetectionResult{"und", 0.0f, false, {}};
    }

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
        const double cyr = static_cast<double>(cyrillic_count);
        if (uk_specific > 0 && ru_specific == 0) {
            scores["uk"] += cyr * 3.0 + static_cast<double>(uk_specific) * 4.0;
            scores["ru"] += cyr * 0.3;
        } else if (uk_specific > ru_specific) {
            scores["uk"] += cyr * 2.5 + static_cast<double>(uk_specific) * 3.0;
            scores["ru"] += cyr * 0.8 + static_cast<double>(ru_specific) * 2.0;
        } else {
            scores["ru"] += cyr * 3.0 + static_cast<double>(ru_specific) * 3.0;
            if (uk_specific > 0) {
                scores["uk"] += cyr * 0.8 + static_cast<double>(uk_specific) * 2.0;
            }
        }
    }
    if (greek_count > 0) {
        scores["el"] += static_cast<double>(greek_count) * 3.0;
    }
    if (arabic_count > 0) {
        scores["ar"] += static_cast<double>(arabic_count) * 3.0;
    }
    if (hebrew_count > 0) {
        scores["he"] += static_cast<double>(hebrew_count) * 3.0;
    }
    if (devanagari_count > 0) {
        scores["hi"] += static_cast<double>(devanagari_count) * 3.0;
    }
    if (thai_count > 0) {
        scores["th"] += static_cast<double>(thai_count) * 3.0;
    }

    // Score Latin-script languages using words and n-grams
    if (latin_count > 0) {
        const auto& lexicons = latin_lexicons();
        for (const auto& word : latin_words) {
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
    }

    // Compute total_score across all detected base languages BEFORE filtering by
    // allowed_languages. This prevents both overconfidence (1.0 on disallowed languages)
    // and confidence collapse when multiple regional variants (e.g. en-US, en-GB) share a base.
    double total_score = 0.0;
    for (const auto& [lang, score] : scores) {
        if (score > 0.0) {
            total_score += score;
        }
    }
    if (total_score <= 0.0) {
        return LanguageDetectionResult{"und", 0.0f, false, {}};
    }

    // Filter against allowed_languages if specified
    std::vector<std::pair<LanguageTag, double>> ranked;
    if (!allowed_normalized.empty()) {
        std::unordered_set<std::string> emitted_tags;
        for (const auto& allowed : allowed_normalized) {
            if (!emitted_tags.insert(allowed).second) {
                continue;
            }
            double score = 0.0;
            const auto exact_it = scores.find(allowed);
            if (exact_it != scores.end()) {
                score = exact_it->second;
            } else {
                const std::string_view base = base_language_subtag(allowed);
                const auto base_it = scores.find(base);
                if (base_it != scores.end()) {
                    score = base_it->second;
                }
            }
            if (score > 0.0) {
                ranked.emplace_back(allowed, score);
            }
        }
    } else {
        ranked.reserve(scores.size());
        for (const auto& [lang, score] : scores) {
            if (score > 0.0) {
                ranked.emplace_back(std::string(lang), score);
            }
        }
    }

    if (ranked.empty()) {
        return LanguageDetectionResult{"und", 0.0f, false, {}};
    }

    if (!allowed_normalized.empty()) {
        std::stable_sort(ranked.begin(), ranked.end(),
                         [](const auto& a, const auto& b) { return a.second > b.second; });
    } else {
        std::sort(ranked.begin(), ranked.end(), [](const auto& a, const auto& b) {
            if (a.second != b.second) {
                return a.second > b.second;
            }
            return a.first < b.first;
        });
    }

    // Dampen confidence on very weak Latin evidence (e.g. a single ambiguous token).
    const double top_score = ranked.front().second;
    const bool non_latin_dominant = (total_letters - latin_count) > latin_count;
    const double evidence_scale = non_latin_dominant
                                      ? std::min(1.0, static_cast<double>(total_letters) / 2.0)
                                      : std::min(1.0, top_score / 4.0);

    std::vector<LanguageDetectionCandidate> candidates;
    const std::size_t limit = std::min(options.max_candidates, ranked.size());
    candidates.reserve(limit);
    for (std::size_t idx = 0; idx < limit; ++idx) {
        double conf = (ranked[idx].second / total_score) * evidence_scale;
        conf = std::clamp(conf, 0.0, 1.0);
        candidates.push_back(
            LanguageDetectionCandidate{ranked[idx].first, static_cast<float>(conf)});
    }

    const LanguageDetectionCandidate& best = candidates.front();
    const bool reliable = best.confidence >= options.min_confidence;
    return LanguageDetectionResult{
        best.language,
        best.confidence,
        reliable,
        std::move(candidates),
    };
}

}  // namespace breezly
