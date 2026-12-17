#ifndef BREEZLY_C_H
#define BREEZLY_C_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#if defined(_WIN32) && defined(BREEZLY_C_SHARED)
#if defined(BREEZLY_C_EXPORTS)
#define BT_API __declspec(dllexport)
#else
#define BT_API __declspec(dllimport)
#endif
#elif defined(BREEZLY_C_SHARED) && (defined(__GNUC__) || defined(__clang__))
#define BT_API __attribute__((visibility("default")))
#else
#define BT_API
#endif

#define BT_VERSION_MAJOR 0
#define BT_VERSION_MINOR 1
#define BT_VERSION_PATCH 0

typedef enum bt_status {
    BT_OK = 0,
    BT_ERR_INVALID_ARGUMENT = 1,
    BT_ERR_INVALID_UTF8 = 2,
    BT_ERR_UNSUPPORTED_LANGUAGE_PAIR = 3,
    BT_ERR_ENGINE_UNAVAILABLE = 4,
    BT_ERR_MODEL_NOT_FOUND = 5,
    BT_ERR_MODEL_LOAD_FAILED = 6,
    BT_ERR_INSUFFICIENT_MEMORY = 7,
    BT_ERR_RESOURCE_BUSY = 8,
    BT_ERR_INPUT_TOO_LARGE = 9,
    BT_ERR_TRANSLATION_FAILED = 10,
    BT_ERR_PLACEHOLDER_CORRUPTED = 11,
    BT_ERR_INVALID_STREAM_STATE = 12,
    BT_ERR_CANCELLED = 13,
    BT_ERR_INTERNAL_ERROR = 14,
    BT_ERR_UNSUPPORTED_LANGUAGE = 15,
} bt_status_t;

typedef enum bt_stream_state {
    BT_STREAM_ACTIVE = 0,
    BT_STREAM_FINISHED = 1,
    BT_STREAM_CANCELLED = 2,
    BT_STREAM_FAILED = 3,
} bt_stream_state_t;

/* Error out-parameter. Functions zero-initialize out_error on entry without freeing
 * previous pointers; callers must invoke bt_error_clear() before reusing a populated error. */
typedef struct bt_error {
    bt_status_t status;
    char* message;
    char* engine_id;
} bt_error_t;

/* clang-format off */
#define BT_ERROR_INIT {BT_OK, NULL, NULL}
/* clang-format on */

typedef struct bt_engine bt_engine_t;
typedef struct bt_glossary bt_glossary_t;
typedef struct bt_cache bt_cache_t;
typedef struct bt_translator bt_translator_t;
typedef struct bt_session bt_session_t;
typedef struct bt_stream bt_stream_t;
typedef struct bt_cancel_token bt_cancel_token_t;

/* Extensible input structures include struct_size as their first member.
 * Always initialize via bt_*_default() (or set struct_size = sizeof(bt_*_t)) before passing. */
typedef struct bt_translator_config {
    size_t struct_size;
    size_t max_input_bytes;
    size_t max_output_bytes;
} bt_translator_config_t;

typedef struct bt_cache_config {
    size_t struct_size;
    size_t max_entries;
    size_t max_bytes;
} bt_cache_config_t;

typedef struct bt_cache_stats_s {
    size_t entries;
    size_t bytes;
    uint64_t hits;
    uint64_t misses;
    uint64_t evictions;
} bt_cache_stats_t;

typedef struct bt_placeholder_options {
    size_t struct_size;
    bool enabled;
    bool protect_braced_variables;
    bool protect_identifiers;
    bool protect_urls;
    bool protect_html_tags;
    bool protect_inline_code;
    bool protect_printf_tokens;
    const char* const* custom_literals;
    size_t custom_literal_count;
} bt_placeholder_options_t;

typedef struct bt_translation_options {
    size_t struct_size;
    const bt_glossary_t* glossary;
    bt_placeholder_options_t placeholder_protection;
    bool use_cache;
} bt_translation_options_t;

typedef struct bt_stream_options {
    size_t struct_size;
    size_t max_buffer_bytes;
    bt_translation_options_t translation_options;
    /* When used with bt_session_create_stream(), controls whether translation_options.use_cache
     * overrides the session's use_cache setting. Default is false (inherit session setting). */
    bool override_use_cache;
} bt_stream_options_t;

typedef struct bt_translation_result {
    char* text;
    /* Exact byte length of text (excluding the guaranteed trailing NUL terminator), preserving
     * valid UTF-8 strings that contain embedded NUL bytes. */
    size_t text_len;
    char* source_language;
    char* target_language;
    char* engine_id;
    char* model_id;
    char* model_version;
    bool from_cache;
} bt_translation_result_t;

typedef struct bt_language_detection_result {
    char* language;
    float confidence;
    bool is_reliable;
} bt_language_detection_result_t;

typedef struct bt_translation_result_list {
    bt_translation_result_t* items;
    size_t count;
} bt_translation_result_list_t;

/* Callback signatures for custom C engines. */
typedef bool (*bt_engine_supports_fn)(void* user_data, const char* source_lang,
                                      const char* target_lang);

/* Writes UTF-8 output into out_buffer (capacity out_capacity including NUL).
 * On success, writes required byte length (excluding NUL) to *out_written and returns BT_OK.
 * If out_buffer is NULL or out_capacity is too small, sets *out_written to required size
 * (excluding NUL) and returns BT_ERR_INSUFFICIENT_MEMORY so the adapter can grow and retry
 * (up to a hard safety cap of 16 MiB).
 *
 * Thread safety:
 * - supports() and translate() callbacks may be invoked concurrently if the translator or session
 *   is used from multiple threads.
 * - bt_glossary_t handles must not be mutated via bt_glossary_add_rule() or
 *   bt_glossary_add_rule_ex() concurrently with bt_translator_translate(), bt_session_create(),
 *   or bt_stream_create(). Sessions and streams snapshot glossary rules upon creation. */
typedef bt_status_t (*bt_engine_translate_fn)(void* user_data, const char* text, size_t text_len,
                                              const char* source_lang, const char* target_lang,
                                              char* out_buffer, size_t out_capacity,
                                              size_t* out_written);

typedef void (*bt_engine_destroy_fn)(void* user_data);

typedef struct bt_engine_vtable {
    size_t struct_size;
    const char* engine_id;
    const char* model_version;
    size_t max_input_bytes; /* 0 = unlimited */
    bt_engine_supports_fn supports;
    bt_engine_translate_fn translate;
    bt_engine_destroy_fn destroy_user_data;
    void* user_data;
} bt_engine_vtable_t;

/* Version & defaults */
BT_API const char* bt_version_string(void);
BT_API bt_translator_config_t bt_translator_config_default(void);
BT_API bt_cache_config_t bt_cache_config_default(void);
BT_API bt_placeholder_options_t bt_placeholder_options_default(void);
BT_API bt_translation_options_t bt_translation_options_default(void);
BT_API bt_stream_options_t bt_stream_options_default(void);

/* Error & result cleanup */
BT_API void bt_error_clear(bt_error_t* error);
BT_API void bt_translation_result_free(bt_translation_result_t* result);
BT_API void bt_translation_result_list_free(bt_translation_result_list_t* list);
BT_API void bt_language_detection_result_free(bt_language_detection_result_t* result);

/* Language detection */
BT_API bt_status_t bt_detect_language(const char* text, size_t text_len,
                                      bt_language_detection_result_t* out_result,
                                      bt_error_t* out_error);

/* Cancellation token (thread-safe trigger via bt_cancel_token_cancel) */
BT_API bt_cancel_token_t* bt_cancel_token_create(void);
BT_API void bt_cancel_token_cancel(bt_cancel_token_t* token);
BT_API bool bt_cancel_token_is_cancelled(const bt_cancel_token_t* token);
BT_API void bt_cancel_token_destroy(bt_cancel_token_t* token);

/* Custom C engine */
BT_API bt_status_t bt_engine_create(const bt_engine_vtable_t* vtable, bt_engine_t** out_engine,
                                    bt_error_t* out_error);
BT_API void bt_engine_destroy(bt_engine_t* engine);

/* Glossary */
BT_API bt_status_t bt_glossary_create(const char* source_lang, const char* target_lang,
                                      bt_glossary_t** out_glossary, bt_error_t* out_error);
BT_API bt_status_t bt_glossary_add_rule(bt_glossary_t* glossary, const char* source_term,
                                        const char* target_term, bool case_sensitive,
                                        bt_error_t* out_error);
BT_API bt_status_t bt_glossary_add_rule_ex(bt_glossary_t* glossary, const char* source_term,
                                           const char* target_term, bool case_sensitive,
                                           bool match_whole_word, bt_error_t* out_error);
BT_API size_t bt_glossary_size(const bt_glossary_t* glossary);
BT_API void bt_glossary_destroy(bt_glossary_t* glossary);

/* Thread-safe bounded LRU cache */
BT_API bt_status_t bt_cache_create(const bt_cache_config_t* config, bt_cache_t** out_cache,
                                   bt_error_t* out_error);
BT_API void bt_cache_clear(bt_cache_t* cache);
BT_API bt_cache_stats_t bt_cache_stats(const bt_cache_t* cache);
BT_API void bt_cache_destroy(bt_cache_t* cache);

/* Translator */
BT_API bt_status_t bt_translator_create(bt_engine_t* engine, const bt_translator_config_t* config,
                                        bt_cache_t* cache, bt_translator_t** out_translator,
                                        bt_error_t* out_error);
BT_API bt_status_t bt_translator_translate(const bt_translator_t* translator, const char* text,
                                           size_t text_len, const char* source_lang,
                                           const char* target_lang,
                                           const bt_translation_options_t* options,
                                           const bt_cancel_token_t* cancel_token,
                                           bt_translation_result_t* out_result,
                                           bt_error_t* out_error);
BT_API void bt_translator_destroy(bt_translator_t* translator);

/* Session */
BT_API bt_status_t bt_session_create(const bt_translator_t* translator, const char* source_lang,
                                     const char* target_lang,
                                     const bt_translation_options_t* options,
                                     bt_session_t** out_session, bt_error_t* out_error);
BT_API bt_status_t bt_session_translate(const bt_session_t* session, const char* text,
                                        size_t text_len, const bt_cancel_token_t* cancel_token,
                                        bt_translation_result_t* out_result, bt_error_t* out_error);
BT_API void bt_session_destroy(bt_session_t* session);

/* Streaming */
BT_API bt_status_t bt_stream_create(const bt_translator_t* translator, const char* source_lang,
                                    const char* target_lang, const bt_stream_options_t* options,
                                    bt_stream_t** out_stream, bt_error_t* out_error);
BT_API bt_status_t bt_session_create_stream(const bt_session_t* session,
                                            const bt_stream_options_t* options,
                                            bt_stream_t** out_stream, bt_error_t* out_error);
BT_API bt_status_t bt_stream_push(bt_stream_t* stream, const char* chunk, size_t chunk_len,
                                  const bt_cancel_token_t* cancel_token,
                                  bt_translation_result_list_t* out_results, bt_error_t* out_error);
BT_API bt_status_t bt_stream_finish(bt_stream_t* stream, const bt_cancel_token_t* cancel_token,
                                    bt_translation_result_list_t* out_results,
                                    bt_error_t* out_error);
BT_API void bt_stream_cancel(bt_stream_t* stream);
BT_API bt_stream_state_t bt_stream_state(const bt_stream_t* stream);
BT_API size_t bt_stream_buffered_bytes(const bt_stream_t* stream);
BT_API void bt_stream_destroy(bt_stream_t* stream);

#ifdef __cplusplus
}
#endif

#endif /* BREEZLY_C_H */
