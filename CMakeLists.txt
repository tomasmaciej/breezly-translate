cmake_minimum_required(VERSION 3.24)
project(BreezlyTranslate VERSION 0.8.0 LANGUAGES C CXX)

option(BREEZLY_TRANSLATE_ENABLE_SANITIZERS "Enable ASan and UBSan (GCC/Clang)" OFF)
option(BREEZLY_TRANSLATE_BUILD_C_API "Build C ABI bindings" ON)
option(BREEZLY_TRANSLATE_BUILD_BERGAMOT_ENGINE "Build Mozilla Bergamot engine adapter" ON)
option(BREEZLY_TRANSLATE_BUILD_MLKIT_ENGINE "Build Google ML Kit engine adapter" ON)
set(BREEZLY_TRANSLATE_BERGAMOT_SDK_DIR "" CACHE PATH "Optional path to Mozilla bergamot-translator SDK")

find_package(Threads REQUIRED)

add_library(breezly_translate STATIC
    src/breezly_translate/translator.cpp
    src/breezly_translate/core/translation_pipeline.cpp
    src/breezly_translate/core/translation_session.cpp
    src/breezly_translate/language/language_tag.cpp
    src/breezly_translate/language/language_registry.cpp
    src/breezly_translate/language/language_detector.cpp
    src/breezly_translate/resource/standalone_provider.cpp
    src/breezly_translate/text/utf8.cpp
    src/breezly_translate/text/sentence_segmenter.cpp
    src/breezly_translate/text/glossary.cpp
    src/breezly_translate/text/placeholder_protection.cpp
    src/breezly_translate/streaming/sentence_buffer.cpp
    src/breezly_translate/streaming/translation_stream.cpp
    src/breezly_translate/cache/translation_cache.cpp
)
add_library(BreezlyTranslate::Core ALIAS breezly_translate)

target_compile_features(breezly_translate PUBLIC cxx_std_20)
target_include_directories(breezly_translate PUBLIC "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src>")
target_link_libraries(breezly_translate PUBLIC Threads::Threads)
set_target_properties(breezly_translate PROPERTIES CXX_EXTENSIONS OFF POSITION_INDEPENDENT_CODE ON)

function(breezly_translate_warnings target)
    set_target_properties(${target} PROPERTIES C_EXTENSIONS OFF CXX_EXTENSIONS OFF)
    if(MSVC)
        target_compile_options(${target} PRIVATE /W4 /utf-8)
    else()
        target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic)
    endif()
endfunction()

breezly_translate_warnings(breezly_translate)

if(BREEZLY_TRANSLATE_ENABLE_SANITIZERS)
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang" AND NOT MSVC)
        target_compile_options(breezly_translate PUBLIC -fsanitize=address,undefined -fno-omit-frame-pointer)
        target_link_options(breezly_translate PUBLIC -fsanitize=address,undefined)
    else()
        message(FATAL_ERROR "Sanitizer option requires GCC or Clang with GNU-style flags")
    endif()
endif()

if(BREEZLY_TRANSLATE_BUILD_BERGAMOT_ENGINE OR BREEZLY_TRANSLATE_BUILD_MLKIT_ENGINE)
    add_library(breezly_translate_engine_common STATIC
        engines/common/model_manifest.cpp
    )
    add_library(BreezlyTranslate::EngineCommon ALIAS breezly_translate_engine_common)
    target_include_directories(breezly_translate_engine_common PUBLIC "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}>")
    target_link_libraries(breezly_translate_engine_common PUBLIC BreezlyTranslate::Core)
    set_target_properties(breezly_translate_engine_common PROPERTIES POSITION_INDEPENDENT_CODE ON)
    breezly_translate_warnings(breezly_translate_engine_common)
endif()

if(BREEZLY_TRANSLATE_BUILD_BERGAMOT_ENGINE)
    add_library(breezly_translate_bergamot STATIC
        engines/bergamot/bergamot_engine.cpp
    )
    add_library(BreezlyTranslate::Bergamot ALIAS breezly_translate_bergamot)
    target_include_directories(breezly_translate_bergamot PUBLIC "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}>")
    target_link_libraries(breezly_translate_bergamot PUBLIC BreezlyTranslate::EngineCommon)
    set_target_properties(breezly_translate_bergamot PROPERTIES POSITION_INDEPENDENT_CODE ON)
    breezly_translate_warnings(breezly_translate_bergamot)
    if(BREEZLY_TRANSLATE_BERGAMOT_SDK_DIR)
        target_compile_definitions(breezly_translate_bergamot PRIVATE BREEZLY_TRANSLATE_HAS_BERGAMOT_SDK=1)
        target_include_directories(breezly_translate_bergamot PRIVATE "${BREEZLY_TRANSLATE_BERGAMOT_SDK_DIR}/include")
    endif()
endif()

if(BREEZLY_TRANSLATE_BUILD_MLKIT_ENGINE)
    add_library(breezly_translate_mlkit STATIC
        engines/mlkit/mlkit_engine.cpp
    )
    add_library(BreezlyTranslate::MlKit ALIAS breezly_translate_mlkit)
    target_include_directories(breezly_translate_mlkit PUBLIC "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}>")
    target_link_libraries(breezly_translate_mlkit PUBLIC BreezlyTranslate::EngineCommon)
    set_target_properties(breezly_translate_mlkit PROPERTIES POSITION_INDEPENDENT_CODE ON)
    breezly_translate_warnings(breezly_translate_mlkit)
endif()

if(BREEZLY_TRANSLATE_BUILD_C_API)
    add_library(breezly_translate_c STATIC
        bindings/c/breezly_translate_c.cpp
    )
    add_library(BreezlyTranslate::C ALIAS breezly_translate_c)
    target_include_directories(breezly_translate_c PUBLIC "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/bindings/c>")
    target_link_libraries(breezly_translate_c PUBLIC BreezlyTranslate::Core)
    set_target_properties(breezly_translate_c PROPERTIES POSITION_INDEPENDENT_CODE ON)
    breezly_translate_warnings(breezly_translate_c)
endif()

if(PROJECT_IS_TOP_LEVEL)
    include(CTest)
endif()

if(BUILD_TESTING)
    add_executable(breezly_translate_tests tests/translation_tests.cpp)
    target_link_libraries(breezly_translate_tests PRIVATE BreezlyTranslate::Core)
    breezly_translate_warnings(breezly_translate_tests)
    foreach(test_name IN ITEMS basic validation utf8 language limits unsupported engine_errors
            cancellation reuse switch_model lease_lifetime lease_move concurrency waiting_cancel
            retry_failure output_validation provider_injection identity exception_release)
        add_test(NAME breezly_translate_${test_name} COMMAND breezly_translate_tests ${test_name})
        set_tests_properties(breezly_translate_${test_name} PROPERTIES TIMEOUT 20)
    endforeach()

    add_executable(breezly_translate_streaming_tests tests/streaming_tests.cpp)
    target_link_libraries(breezly_translate_streaming_tests PRIVATE BreezlyTranslate::Core)
    breezly_translate_warnings(breezly_translate_streaming_tests)
    foreach(test_name IN ITEMS basic_streaming abbreviations_and_decimals cjk_and_paragraphs
            incremental_utf8 buffer_limit_and_forced_split state_and_cancellation custom_segmenter)
        add_test(NAME breezly_translate_stream_${test_name} COMMAND breezly_translate_streaming_tests ${test_name})
        set_tests_properties(breezly_translate_stream_${test_name} PROPERTIES TIMEOUT 20)
    endforeach()

    add_executable(breezly_translate_text_tests tests/text_protection_tests.cpp)
    target_link_libraries(breezly_translate_text_tests PRIVATE BreezlyTranslate::Core)
    breezly_translate_warnings(breezly_translate_text_tests)
    foreach(test_name IN ITEMS glossary_basic_and_restoration glossary_corruption_and_validation
            placeholder_kinds_and_restoration placeholder_corruption_detection)
        add_test(NAME breezly_translate_text_${test_name} COMMAND breezly_translate_text_tests ${test_name})
        set_tests_properties(breezly_translate_text_${test_name} PROPERTIES TIMEOUT 20)
    endforeach()

    add_executable(breezly_translate_pipeline_tests tests/pipeline_session_tests.cpp)
    target_link_libraries(breezly_translate_pipeline_tests PRIVATE BreezlyTranslate::Core)
    breezly_translate_warnings(breezly_translate_pipeline_tests)
    foreach(test_name IN ITEMS pipeline_placeholder_protection pipeline_glossary
            pipeline_combined_no_token_collision stream_with_options
            session_lifecycle_and_reload session_concurrency)
        add_test(NAME breezly_translate_pipeline_${test_name} COMMAND breezly_translate_pipeline_tests ${test_name})
        set_tests_properties(breezly_translate_pipeline_${test_name} PROPERTIES TIMEOUT 20)
    endforeach()

    add_executable(breezly_translate_cache_registry_tests tests/cache_registry_tests.cpp)
    target_link_libraries(breezly_translate_cache_registry_tests PRIVATE BreezlyTranslate::Core)
    breezly_translate_warnings(breezly_translate_cache_registry_tests)
    foreach(test_name IN ITEMS cache_hit_miss_and_bypass cache_eviction_lru_and_byte_bounds
            cache_with_placeholders_and_stream cache_concurrency language_registry_and_aliases)
        add_test(NAME breezly_translate_cache_reg_${test_name} COMMAND breezly_translate_cache_registry_tests ${test_name})
        set_tests_properties(breezly_translate_cache_reg_${test_name} PROPERTIES TIMEOUT 20)
    endforeach()

    add_executable(breezly_translate_lang_detect_tests tests/language_detection_tests.cpp)
    target_link_libraries(breezly_translate_lang_detect_tests PRIVATE BreezlyTranslate::Core)
    breezly_translate_warnings(breezly_translate_lang_detect_tests)
    foreach(test_name IN ITEMS detect_scripts detect_latin_languages
            detect_validation_and_undetermined detect_allowed_languages_filter
            auto_detect_pipeline_and_custom_detector)
        add_test(NAME breezly_translate_detect_${test_name} COMMAND breezly_translate_lang_detect_tests ${test_name})
        set_tests_properties(breezly_translate_detect_${test_name} PROPERTIES TIMEOUT 20)
    endforeach()

    if(BREEZLY_TRANSLATE_BUILD_BERGAMOT_ENGINE AND BREEZLY_TRANSLATE_BUILD_MLKIT_ENGINE)
        add_executable(breezly_translate_engines_tests tests/engines_tests.cpp)
        target_link_libraries(breezly_translate_engines_tests PRIVATE BreezlyTranslate::Bergamot BreezlyTranslate::MlKit)
        breezly_translate_warnings(breezly_translate_engines_tests)
        foreach(test_name IN ITEMS manifest_parse_and_validation bergamot_lifecycle_and_translation
                bergamot_errors_and_cancellation mlkit_offline_and_download_policy
                mlkit_c_bridge_and_cancellation)
            add_test(NAME breezly_translate_engines_${test_name} COMMAND breezly_translate_engines_tests ${test_name})
            set_tests_properties(breezly_translate_engines_${test_name} PROPERTIES TIMEOUT 20)
        endforeach()
    endif()

    if(BREEZLY_TRANSLATE_BUILD_C_API)
        add_executable(breezly_translate_c_api_tests tests/c_api_tests.c)
        target_compile_features(breezly_translate_c_api_tests PRIVATE c_std_11)
        target_link_libraries(breezly_translate_c_api_tests PRIVATE BreezlyTranslate::C)
        breezly_translate_warnings(breezly_translate_c_api_tests)
        foreach(test_name IN ITEMS basic_and_version validation_and_errors
                glossary_and_placeholders cache_and_session streaming_and_cancellation)
            add_test(NAME breezly_translate_c_api_${test_name} COMMAND breezly_translate_c_api_tests ${test_name})
            set_tests_properties(breezly_translate_c_api_${test_name} PROPERTIES TIMEOUT 20)
        endforeach()
    endif()
endif()

# Explicit developer targets: normal builds never modify source files.
if(PROJECT_IS_TOP_LEVEL)
    find_program(CLANG_FORMAT_EXECUTABLE NAMES clang-format clang-format-22 clang-format-21 clang-format-20 clang-format-19 clang-format-18 clang-format-17 clang-format-16)
    file(GLOB_RECURSE BREEZLY_TRANSLATE_FORMAT_FILES CONFIGURE_DEPENDS
        "${PROJECT_SOURCE_DIR}/src/*.hpp" "${PROJECT_SOURCE_DIR}/src/*.h"
        "${PROJECT_SOURCE_DIR}/src/*.cpp" "${PROJECT_SOURCE_DIR}/src/*.c"
        "${PROJECT_SOURCE_DIR}/engines/*.hpp" "${PROJECT_SOURCE_DIR}/engines/*.h"
        "${PROJECT_SOURCE_DIR}/engines/*.cpp" "${PROJECT_SOURCE_DIR}/engines/*.c"
        "${PROJECT_SOURCE_DIR}/bindings/*.hpp" "${PROJECT_SOURCE_DIR}/bindings/*.h"
        "${PROJECT_SOURCE_DIR}/bindings/*.cpp" "${PROJECT_SOURCE_DIR}/bindings/*.c"
        "${PROJECT_SOURCE_DIR}/tests/*.hpp" "${PROJECT_SOURCE_DIR}/tests/*.h"
        "${PROJECT_SOURCE_DIR}/tests/*.cpp" "${PROJECT_SOURCE_DIR}/tests/*.c")
    if(CLANG_FORMAT_EXECUTABLE)
        add_custom_target(format
            COMMAND "${CLANG_FORMAT_EXECUTABLE}" --style=file -i ${BREEZLY_TRANSLATE_FORMAT_FILES}
            VERBATIM COMMENT "Formatting C/C++ sources")
        add_custom_target(format-check
            COMMAND "${CLANG_FORMAT_EXECUTABLE}" --style=file --dry-run --Werror ${BREEZLY_TRANSLATE_FORMAT_FILES}
            VERBATIM COMMENT "Checking C/C++ formatting")
    else()
        message(STATUS "clang-format not found; install version 16 or newer to use format targets")
        foreach(format_target IN ITEMS format format-check)
            add_custom_target(${format_target}
                COMMAND ${CMAKE_COMMAND} -E echo "clang-format >= 16 is required"
                COMMAND ${CMAKE_COMMAND} -E false VERBATIM)
        endforeach()
    endif()
endif()
