cmake_minimum_required(VERSION 3.24)
project(Breezly VERSION 0.1.0 LANGUAGES C CXX)

include(GNUInstallDirs)
include(CMakePackageConfigHelpers)

option(BREEZLY_ENABLE_SANITIZERS "Enable ASan and UBSan (GCC/Clang)" OFF)
option(BREEZLY_ENABLE_TSAN "Enable ThreadSanitizer (GCC/Clang)" OFF)
option(BREEZLY_BUILD_FUZZERS "Build libFuzzer targets (requires Clang)" OFF)
option(BREEZLY_BUILD_C_API "Build C ABI bindings" ON)
option(BREEZLY_BUILD_SHARED "Build shared C11 ABI library (Breezly::CShared)" OFF)
option(BREEZLY_INSTALL "Generate install rules, CMake config, and pkg-config files" ${PROJECT_IS_TOP_LEVEL})
option(BREEZLY_BUILD_TESTS "Build breezly-translate test targets" ${PROJECT_IS_TOP_LEVEL})
option(BREEZLY_BUILD_BERGAMOT_ENGINE "Build Mozilla Bergamot engine adapter" ON)
option(BREEZLY_BUILD_MLKIT_ENGINE "Build Google ML Kit engine adapter" ON)
if(ANDROID)
    option(BREEZLY_MLKIT_ANDROID_JNI "Build Android JNI bridge for Google ML Kit" ON)
else()
    option(BREEZLY_MLKIT_ANDROID_JNI "Build Android JNI bridge for Google ML Kit" OFF)
endif()
option(BREEZLY_MLKIT_IOS_OBJCXX "Build iOS Objective-C++ bridge for Google ML Kit (requires MLKitTranslate SDK)" OFF)
option(BREEZLY_BUILD_BENCHMARKS "Build performance benchmarks" OFF)
option(BREEZLY_BUILD_EXAMPLES "Build example CLI tools" OFF)
set(BREEZLY_BERGAMOT_SDK_DIR "" CACHE PATH "Optional path to Mozilla bergamot-translator SDK")
option(BREEZLY_BERGAMOT_ALLOW_NO_BLAS "Allow building Bergamot without BLAS/MKL/Accelerate/Ruy (not recommended)" OFF)
if(WIN32)
    option(BREEZLY_BERGAMOT_STATIC_LIBS "Link Bergamot against static system libraries" ON)
else()
    option(BREEZLY_BERGAMOT_STATIC_LIBS "Link Bergamot against static system libraries (requires static BLAS/OpenBLAS)" OFF)
endif()

find_package(Threads REQUIRED)

add_library(breezly STATIC
    src/breezly/translator.cpp
    src/breezly/core/translation_pipeline.cpp
    src/breezly/core/translation_session.cpp
    src/breezly/language/language_tag.cpp
    src/breezly/language/language_registry.cpp
    src/breezly/language/language_detector.cpp
    src/breezly/resource/standalone_provider.cpp
    src/breezly/text/utf8.cpp
    src/breezly/text/sentence_segmenter.cpp
    src/breezly/text/glossary.cpp
    src/breezly/text/placeholder_protection.cpp
    src/breezly/streaming/sentence_buffer.cpp
    src/breezly/streaming/translation_stream.cpp
    src/breezly/cache/translation_cache.cpp
)
add_library(Breezly::Core ALIAS breezly)

target_compile_features(breezly PUBLIC cxx_std_20)
target_include_directories(breezly PUBLIC
    "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src>"
    "$<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>"
)
target_link_libraries(breezly PUBLIC Threads::Threads)
set_target_properties(breezly PROPERTIES CXX_EXTENSIONS OFF POSITION_INDEPENDENT_CODE ON)

function(breezly_warnings target)
    set_target_properties(${target} PROPERTIES C_EXTENSIONS OFF CXX_EXTENSIONS OFF)
    if(MSVC)
        target_compile_options(${target} PRIVATE /W4 /utf-8)
    else()
        target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic)
    endif()
endfunction()

breezly_warnings(breezly)

if(BREEZLY_ENABLE_SANITIZERS AND BREEZLY_ENABLE_TSAN)
    message(FATAL_ERROR "BREEZLY_ENABLE_SANITIZERS and BREEZLY_ENABLE_TSAN cannot be enabled together")
endif()

if(BREEZLY_ENABLE_SANITIZERS)
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang" AND NOT MSVC)
        target_compile_options(breezly PUBLIC
            "$<BUILD_INTERFACE:-fsanitize=address,undefined;-fno-omit-frame-pointer>")
        target_link_options(breezly PUBLIC "$<BUILD_INTERFACE:-fsanitize=address,undefined>")
    else()
        message(FATAL_ERROR "Sanitizer option requires GCC or Clang with GNU-style flags")
    endif()
endif()

if(BREEZLY_ENABLE_TSAN)
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang" AND NOT MSVC)
        target_compile_options(breezly PUBLIC
            "$<BUILD_INTERFACE:-fsanitize=thread;-fno-omit-frame-pointer>")
        target_link_options(breezly PUBLIC "$<BUILD_INTERFACE:-fsanitize=thread>")
    else()
        message(FATAL_ERROR "TSan option requires GCC or Clang with GNU-style flags")
    endif()
endif()

if(BREEZLY_BUILD_FUZZERS)
    if(BREEZLY_ENABLE_TSAN)
        message(FATAL_ERROR "BREEZLY_BUILD_FUZZERS and BREEZLY_ENABLE_TSAN cannot be enabled together")
    endif()
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang" AND NOT MSVC)
        target_compile_options(breezly PUBLIC
            "$<BUILD_INTERFACE:-fsanitize=fuzzer-no-link;-fno-omit-frame-pointer>")
        target_link_options(breezly PUBLIC "$<BUILD_INTERFACE:-fsanitize=fuzzer-no-link>")
    else()
        message(FATAL_ERROR "BREEZLY_BUILD_FUZZERS requires Clang with libFuzzer support")
    endif()
endif()

if(BREEZLY_BUILD_BERGAMOT_ENGINE OR BREEZLY_BUILD_MLKIT_ENGINE)
    add_library(breezly_engine_common STATIC
        engines/common/model_manifest.cpp
    )
    add_library(Breezly::EngineCommon ALIAS breezly_engine_common)
    target_include_directories(breezly_engine_common PUBLIC
        "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/engines/include>"
        "$<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>"
    )
    target_link_libraries(breezly_engine_common PUBLIC Breezly::Core)
    set_target_properties(breezly_engine_common PROPERTIES POSITION_INDEPENDENT_CODE ON)
    breezly_warnings(breezly_engine_common)
endif()

if(BREEZLY_BUILD_BERGAMOT_ENGINE)
    add_library(breezly_bergamot STATIC
        engines/bergamot/bergamot_config_builder.cpp
        engines/bergamot/bergamot_engine.cpp
    )
    add_library(Breezly::Bergamot ALIAS breezly_bergamot)
    target_link_libraries(breezly_bergamot PUBLIC Breezly::EngineCommon)
    set_target_properties(breezly_bergamot PROPERTIES POSITION_INDEPENDENT_CODE ON)
    breezly_warnings(breezly_bergamot)
    if(BREEZLY_BERGAMOT_SDK_DIR)
        get_filename_component(_breezly_bergamot_sdk_dir "${BREEZLY_BERGAMOT_SDK_DIR}" ABSOLUTE)
        if(NOT EXISTS "${_breezly_bergamot_sdk_dir}/CMakeLists.txt")
            message(FATAL_ERROR
                "BREEZLY_BERGAMOT_SDK_DIR='${BREEZLY_BERGAMOT_SDK_DIR}' does not contain "
                "CMakeLists.txt. Run ./scripts/setup_bergamot.sh --sdk first.")
        endif()
        if(NOT EXISTS "${_breezly_bergamot_sdk_dir}/3rd_party/marian-dev/CMakeLists.txt")
            message(FATAL_ERROR
                "Bergamot submodules appear uninitialized under '${_breezly_bergamot_sdk_dir}'. "
                "Run: git -C '${_breezly_bergamot_sdk_dir}' submodule update --init --recursive")
        endif()
        set(COMPILE_CUDA OFF CACHE BOOL "Disable CUDA in Marian/Bergamot" FORCE)
        set(COMPILE_CPU ON CACHE BOOL "Enable CPU backend in Marian/Bergamot" FORCE)
        set(USE_SENTENCEPIECE ON CACHE BOOL "Enable SentencePiece in Marian/Bergamot" FORCE)
        set(USE_WASM_COMPATIBLE_SOURCE OFF CACHE BOOL "Disable WASM source mode for native build" FORCE)
        set(BUILD_TESTS OFF CACHE BOOL "Disable Bergamot internal test targets" FORCE)
        # Upstream bergamot-translator defaults USE_STATIC_LIBS=ON, which restricts Marian's
        # find_package(BLAS) to .a archives and silently falls back to a throwing sgemm() stub
        # on distros shipping shared libopenblas.so / libblas.so (e.g. Fedora, Ubuntu).
        set(USE_STATIC_LIBS "${BREEZLY_BERGAMOT_STATIC_LIBS}" CACHE BOOL
            "Link Marian/Bergamot statically against non-system libs" FORCE)
        # CMake 4.x compatibility for upstream sentencepiece/marian-dev submodules (< 3.5).
        if(NOT DEFINED CMAKE_POLICY_VERSION_MINIMUM)
            set(CMAKE_POLICY_VERSION_MINIMUM "3.5")
        endif()
        add_subdirectory(
            "${_breezly_bergamot_sdk_dir}"
            "${CMAKE_CURRENT_BINARY_DIR}/_deps/bergamot-translator"
            EXCLUDE_FROM_ALL)
        if(NOT TARGET bergamot-translator)
            message(FATAL_ERROR
                "Expected target 'bergamot-translator' from '${_breezly_bergamot_sdk_dir}'")
        endif()
        if(NOT BREEZLY_BERGAMOT_ALLOW_NO_BLAS)
            set(_breezly_marian_dir "${_breezly_bergamot_sdk_dir}/3rd_party/marian-dev")
            get_directory_property(_breezly_marian_blas DIRECTORY "${_breezly_marian_dir}" DEFINITION BLAS_FOUND)
            get_directory_property(_breezly_marian_mkl DIRECTORY "${_breezly_marian_dir}" DEFINITION MKL_FOUND)
            get_directory_property(_breezly_marian_ruy DIRECTORY "${_breezly_marian_dir}" DEFINITION USE_RUY)
            get_directory_property(_breezly_marian_apple DIRECTORY "${_breezly_marian_dir}" DEFINITION USE_APPLE_ACCELERATE)
            if(NOT _breezly_marian_blas AND NOT _breezly_marian_mkl
                    AND NOT _breezly_marian_ruy AND NOT _breezly_marian_apple
                    AND NOT BLAS_LIBRARIES AND NOT MKL_LIBRARIES AND NOT APPLE)
                message(FATAL_ERROR
                    "Marian/Bergamot CPU inference requires a BLAS implementation (OpenBLAS, "
                    "reference BLAS, or Intel MKL) for float32 attention sgemm(). Without BLAS, "
                    "Marian builds a throwing sgemm() stub that aborts at runtime. "
                    "Install OpenBLAS (Fedora: 'sudo dnf install openblas-devel blas-devel', "
                    "Ubuntu/Debian: 'sudo apt-get install libopenblas-dev'), remove the build "
                    "directory, and reconfigure (or set -DBREEZLY_BERGAMOT_ALLOW_NO_BLAS=ON).")
            endif()
        endif()
        # Upstream marian-dev/bergamot-translator targets C++11 on older GCC versions:
        # 1) Disable -Werror and noisy -Warray-bounds on third-party targets only (Breezly targets
        #    remain strict).
        # 2) Force-include <cstdint>/<cstddef>/<limits> for C++ sources to fix missing transitive
        #    includes on GCC 13-16 (e.g. marian-dev/src/microsoft/quicksand.h).
        if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang" AND NOT MSVC)
            foreach(_breezly_tp_target IN ITEMS marian bergamot-translator ssplit intgemm
                    sentencepiece-static sentencepiece_train-static yaml-cpp SQLiteCpp fbgemm ruy)
                if(TARGET "${_breezly_tp_target}")
                    target_compile_options("${_breezly_tp_target}" PRIVATE
                        -Wno-error
                        -Wno-array-bounds
                        "$<$<COMPILE_LANGUAGE:CXX>:SHELL:-include cstdint>"
                        "$<$<COMPILE_LANGUAGE:CXX>:SHELL:-include cstddef>"
                        "$<$<COMPILE_LANGUAGE:CXX>:SHELL:-include limits>"
                    )
                endif()
            endforeach()
        endif()
        target_sources(breezly_bergamot PRIVATE engines/bergamot/bergamot_native_runtime.cpp)
        target_compile_definitions(breezly_bergamot PUBLIC BREEZLY_HAS_BERGAMOT_SDK=1)
        target_link_libraries(breezly_bergamot PRIVATE bergamot-translator)
        message(STATUS "Breezly::Bergamot native Mozilla Bergamot SDK enabled (${_breezly_bergamot_sdk_dir})")
    endif()
endif()

if(BREEZLY_BUILD_MLKIT_ENGINE)
    add_library(breezly_mlkit STATIC
        engines/mlkit/mlkit_engine.cpp
    )
    add_library(Breezly::MlKit ALIAS breezly_mlkit)
    target_link_libraries(breezly_mlkit PUBLIC Breezly::EngineCommon)
    set_target_properties(breezly_mlkit PROPERTIES POSITION_INDEPENDENT_CODE ON)
    breezly_warnings(breezly_mlkit)
    if(BREEZLY_MLKIT_ANDROID_JNI)
        if(NOT ANDROID)
            find_package(JNI REQUIRED)
            target_include_directories(breezly_mlkit PUBLIC "$<BUILD_INTERFACE:${JNI_INCLUDE_DIRS}>")
        endif()
        target_sources(breezly_mlkit PRIVATE
            engines/mlkit/platforms/android/mlkit_android_jni_bridge.cpp
        )
        target_compile_definitions(breezly_mlkit PUBLIC BREEZLY_HAS_MLKIT_ANDROID_JNI=1)
        message(STATUS "Breezly::MlKit Android JNI bridge enabled")
    endif()
    if(BREEZLY_MLKIT_IOS_OBJCXX)
        if(NOT APPLE)
            message(FATAL_ERROR "BREEZLY_MLKIT_IOS_OBJCXX requires an Apple iOS toolchain")
        endif()
        enable_language(OBJCXX)
        target_sources(breezly_mlkit PRIVATE
            engines/mlkit/platforms/ios/mlkit_ios_bridge.mm
        )
        set_target_properties(breezly_mlkit PROPERTIES
            OBJCXX_STANDARD 20
            OBJCXX_STANDARD_REQUIRED ON
            OBJCXX_EXTENSIONS OFF
        )
        set_source_files_properties(
            engines/mlkit/platforms/ios/mlkit_ios_bridge.mm
            PROPERTIES COMPILE_OPTIONS "-fobjc-arc"
        )
        target_link_libraries(breezly_mlkit PRIVATE "-framework Foundation")
        target_compile_definitions(breezly_mlkit PUBLIC BREEZLY_HAS_MLKIT_IOS_BRIDGE=1)
        message(STATUS "Breezly::MlKit iOS Objective-C++ bridge enabled")
    endif()
endif()

if(BREEZLY_BUILD_SHARED AND NOT BREEZLY_BUILD_C_API)
    message(FATAL_ERROR "BREEZLY_BUILD_SHARED requires BREEZLY_BUILD_C_API=ON")
endif()

if(BREEZLY_BUILD_C_API)
    add_library(breezly_c STATIC
        bindings/c/breezly_c.cpp
    )
    add_library(Breezly::C ALIAS breezly_c)
    target_include_directories(breezly_c PUBLIC
        "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/bindings/c>"
        "$<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>"
    )
    target_link_libraries(breezly_c PUBLIC Breezly::Core)
    set_target_properties(breezly_c PROPERTIES POSITION_INDEPENDENT_CODE ON)
    breezly_warnings(breezly_c)

    if(BREEZLY_BUILD_SHARED)
        add_library(breezly_c_shared SHARED
            bindings/c/breezly_c.cpp
        )
        add_library(Breezly::CShared ALIAS breezly_c_shared)
        target_include_directories(breezly_c_shared PUBLIC
            "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/bindings/c>"
            "$<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>"
        )
        target_link_libraries(breezly_c_shared PRIVATE Breezly::Core)
        target_compile_definitions(breezly_c_shared
            PRIVATE BREEZLY_C_EXPORTS
            PUBLIC BREEZLY_C_SHARED
        )
        set_target_properties(breezly_c_shared PROPERTIES
            OUTPUT_NAME breezly_c
            VERSION ${PROJECT_VERSION}
            SOVERSION ${PROJECT_VERSION_MAJOR}
            C_VISIBILITY_PRESET hidden
            CXX_VISIBILITY_PRESET hidden
            VISIBILITY_INLINES_HIDDEN ON
        )
        if(WIN32)
            # Prevent import library name collision with static breezly_c.lib on Windows.
            set_target_properties(breezly_c_shared PROPERTIES ARCHIVE_OUTPUT_NAME breezly_c_dll)
        elseif(APPLE)
            target_link_options(breezly_c_shared PRIVATE
                "-Wl,-exported_symbols_list,${CMAKE_CURRENT_SOURCE_DIR}/bindings/c/breezly_c.exports"
            )
            set_target_properties(breezly_c_shared PROPERTIES
                LINK_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/bindings/c/breezly_c.exports"
            )
        elseif(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
            target_link_options(breezly_c_shared PRIVATE
                "-Wl,--version-script=${CMAKE_CURRENT_SOURCE_DIR}/bindings/c/breezly_c.version"
                "-Wl,--exclude-libs,ALL"
            )
            set_target_properties(breezly_c_shared PROPERTIES
                LINK_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/bindings/c/breezly_c.version"
            )
        endif()
        breezly_warnings(breezly_c_shared)
    endif()
endif()

if(BREEZLY_BUILD_TESTS)
    include(CTest)
endif()

if(BREEZLY_BUILD_TESTS AND BUILD_TESTING)
    add_executable(breezly_tests tests/translation_tests.cpp)
    target_link_libraries(breezly_tests PRIVATE Breezly::Core)
    breezly_warnings(breezly_tests)
    foreach(test_name IN ITEMS basic validation utf8 language limits unsupported engine_errors
            cancellation reuse switch_model lease_lifetime lease_move concurrency waiting_cancel
            retry_failure output_validation provider_injection identity exception_release)
        add_test(NAME breezly_${test_name} COMMAND breezly_tests ${test_name})
        set_tests_properties(breezly_${test_name} PROPERTIES TIMEOUT 20)
    endforeach()

    add_executable(breezly_streaming_tests tests/streaming_tests.cpp)
    target_link_libraries(breezly_streaming_tests PRIVATE Breezly::Core)
    breezly_warnings(breezly_streaming_tests)
    foreach(test_name IN ITEMS basic_streaming abbreviations_and_decimals cjk_and_paragraphs
            incremental_utf8 buffer_limit_and_forced_split state_and_cancellation custom_segmenter
            large_unpunctuated_chunk_linear buggy_or_throwing_segmenter
            quotes_ellipsis_and_cjk_closing multibyte_forced_split_no_spaces
            mixed_terminator_not_ellipsis unicode_ellipsis_and_cjk_chunk_invariance
            cjk_multiple_terminators)
        add_test(NAME breezly_stream_${test_name} COMMAND breezly_streaming_tests ${test_name})
        set_tests_properties(breezly_stream_${test_name} PROPERTIES TIMEOUT 20)
    endforeach()

    add_executable(breezly_text_tests tests/text_protection_tests.cpp)
    target_link_libraries(breezly_text_tests PRIVATE Breezly::Core)
    breezly_warnings(breezly_text_tests)
    foreach(test_name IN ITEMS glossary_basic_and_restoration glossary_corruption_and_validation
            placeholder_kinds_and_restoration placeholder_corruption_detection
            glossary_case_whole_word_and_collision placeholder_edge_cases
            glossary_multibyte_utf8_and_overlapping_prefix
            placeholder_boolean_html_and_overlapping_prefix
            glossary_trie_priority_updates_and_copy
            placeholder_printf_positional_double_brace_and_scaling
            glossary_skip_boundary_and_multibyte_longest_match
            placeholder_html_adversarial_linear_time
            glossary_many_placeholders_linear_time
            glossary_nfd_combining_whole_word
            placeholder_and_glossary_prefix_adjacent_no_corruption
            placeholder_many_custom_literals_linear_time
            glossary_greek_romanian_vietnamese_case_folding
            glossary_script_punctuation_and_final_sigma
            placeholder_unicode_right_and_left_boundaries)
        add_test(NAME breezly_text_${test_name} COMMAND breezly_text_tests ${test_name})
        set_tests_properties(breezly_text_${test_name} PROPERTIES TIMEOUT 20)
    endforeach()

    add_executable(breezly_pipeline_tests tests/pipeline_session_tests.cpp)
    target_link_libraries(breezly_pipeline_tests PRIVATE Breezly::Core)
    breezly_warnings(breezly_pipeline_tests)
    foreach(test_name IN ITEMS pipeline_placeholder_protection pipeline_glossary
            pipeline_combined_no_token_collision stream_with_options
            session_lifecycle_and_reload session_concurrency
            session_cache_inheritance_and_limits cross_stage_placeholder_glossary_collision
            whole_word_glossary_adjacent_to_placeholders
            pipeline_aliases_and_moved_from_regressions)
        add_test(NAME breezly_pipeline_${test_name} COMMAND breezly_pipeline_tests ${test_name})
        set_tests_properties(breezly_pipeline_${test_name} PROPERTIES TIMEOUT 20)
    endforeach()

    add_executable(breezly_cache_registry_tests tests/cache_registry_tests.cpp)
    target_link_libraries(breezly_cache_registry_tests PRIVATE Breezly::Core)
    breezly_warnings(breezly_cache_registry_tests)
    foreach(test_name IN ITEMS cache_hit_miss_and_bypass cache_eviction_lru_and_byte_bounds
            cache_with_placeholders_and_stream cache_concurrency language_registry_and_aliases
            cache_no_poisoning cache_byte_bound_zero_and_overwrite)
        add_test(NAME breezly_cache_reg_${test_name} COMMAND breezly_cache_registry_tests ${test_name})
        set_tests_properties(breezly_cache_reg_${test_name} PROPERTIES TIMEOUT 20)
    endforeach()

    add_executable(breezly_lang_detect_tests tests/language_detection_tests.cpp)
    target_link_libraries(breezly_lang_detect_tests PRIVATE Breezly::Core)
    breezly_warnings(breezly_lang_detect_tests)
    foreach(test_name IN ITEMS detect_scripts detect_latin_languages
            detect_validation_and_undetermined detect_allowed_languages_filter
            auto_detect_pipeline_and_custom_detector detect_allowed_regional_and_unknown
            detect_mixed_han_and_kana detect_german_uppercase_sharp_s
            detect_limits_exceptions_and_regional_order
            detect_regional_ties_normalized_and_unreliable
            detect_unsupported_shared_scripts_calibrated
            detect_shared_script_ui_and_unsupported_latin
            detect_cyrillic_word_order_invariance_and_nfd)
        add_test(NAME breezly_detect_${test_name} COMMAND breezly_lang_detect_tests ${test_name})
        set_tests_properties(breezly_detect_${test_name} PROPERTIES TIMEOUT 20)
    endforeach()

    if(BREEZLY_BUILD_BERGAMOT_ENGINE AND BREEZLY_BUILD_MLKIT_ENGINE)
        add_executable(breezly_engines_tests tests/engines_tests.cpp)
        target_link_libraries(breezly_engines_tests PRIVATE Breezly::Bergamot Breezly::MlKit)
        breezly_warnings(breezly_engines_tests)
        foreach(test_name IN ITEMS manifest_parse_and_validation bergamot_lifecycle_and_translation
                bergamot_errors_and_cancellation mlkit_offline_and_download_policy
                mlkit_c_bridge_and_cancellation mlkit_c_bridge_overflow_rejection
                mlkit_custom_id_and_manifest_hardening mlkit_statuses_and_manifest_dups
                manifest_trailing_slash_dot_and_cwd concurrent_load_cancellation_no_deadlock
                manifest_symlink_escape_rejected bergamot_config_builder_and_native_flag
                mlkit_c_bridge_utf8_and_error_paths
                manifest_bergamot_and_mlkit_hardening
                mlkit_per_model_concurrent_loading
                mlkit_c_bridge_stop_token_propagation
                mlkit_concurrent_load_rehash_stress
                manifest_utf8_bom_and_internal_dotdot_rejected
                mlkit_sink_legacy_codes_exceptions_and_cache_isolation)
            add_test(NAME breezly_engines_${test_name} COMMAND breezly_engines_tests ${test_name})
            set_tests_properties(breezly_engines_${test_name} PROPERTIES TIMEOUT 20)
        endforeach()
    endif()

    if(BREEZLY_BUILD_C_API)
        add_executable(breezly_c_api_tests tests/c_api_tests.c)
        target_compile_features(breezly_c_api_tests PRIVATE c_std_11)
        target_link_libraries(breezly_c_api_tests PRIVATE Breezly::C)
        breezly_warnings(breezly_c_api_tests)
        set(_breezly_c_api_test_names
            basic_and_version validation_and_errors glossary_and_placeholders cache_and_session
            streaming_and_cancellation uninit_error_and_overflow coverage_defaults_and_edge_cases
            session_stream_cache_override abi_hardening)
        foreach(test_name IN LISTS _breezly_c_api_test_names)
            add_test(NAME breezly_c_api_${test_name} COMMAND breezly_c_api_tests ${test_name})
            set_tests_properties(breezly_c_api_${test_name} PROPERTIES TIMEOUT 20)
        endforeach()

        if(BREEZLY_BUILD_SHARED)
            add_executable(breezly_c_shared_tests tests/c_api_tests.c)
            target_compile_features(breezly_c_shared_tests PRIVATE c_std_11)
            target_link_libraries(breezly_c_shared_tests PRIVATE Breezly::CShared)
            breezly_warnings(breezly_c_shared_tests)
            foreach(test_name IN LISTS _breezly_c_api_test_names)
                add_test(NAME breezly_c_shared_${test_name}
                         COMMAND breezly_c_shared_tests ${test_name})
                set_tests_properties(breezly_c_shared_${test_name} PROPERTIES TIMEOUT 20)
            endforeach()
        endif()
    endif()
endif()


if(BREEZLY_BUILD_FUZZERS)
    set(_breezly_core_fuzz_targets
        fuzz_utf8
        fuzz_placeholder_protector
        fuzz_glossary
        fuzz_sentence_buffer
        fuzz_language_detector
        fuzz_pipeline_combined)
    foreach(_fuzz_target IN LISTS _breezly_core_fuzz_targets)
        add_executable(${_fuzz_target} fuzz/${_fuzz_target}.cpp)
        target_link_libraries(${_fuzz_target} PRIVATE Breezly::Core)
        target_link_options(${_fuzz_target} PRIVATE -fsanitize=fuzzer)
        breezly_warnings(${_fuzz_target})
    endforeach()

    if(TARGET Breezly::EngineCommon)
        add_executable(fuzz_model_manifest fuzz/fuzz_model_manifest.cpp)
        target_link_libraries(fuzz_model_manifest PRIVATE Breezly::EngineCommon)
        target_link_options(fuzz_model_manifest PRIVATE -fsanitize=fuzzer)
        breezly_warnings(fuzz_model_manifest)
    endif()
endif()

if(BREEZLY_BUILD_BENCHMARKS)
    if(NOT BREEZLY_BUILD_C_API)
        message(FATAL_ERROR "BREEZLY_BUILD_BENCHMARKS requires BREEZLY_BUILD_C_API=ON")
    endif()
    add_executable(breezly_benchmarks benchmarks/breezly_benchmarks.cpp)
    target_include_directories(breezly_benchmarks PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
    target_link_libraries(breezly_benchmarks PRIVATE Breezly::Core Breezly::C)
    breezly_warnings(breezly_benchmarks)
endif()

if(BREEZLY_BUILD_EXAMPLES)
    add_executable(breezly_budgeted_provider_example examples/budgeted_provider_example.cpp)
    target_link_libraries(breezly_budgeted_provider_example PRIVATE Breezly::Core)
    breezly_warnings(breezly_budgeted_provider_example)
    if(BREEZLY_BUILD_BERGAMOT_ENGINE)
        add_executable(breezly_bergamot_cli examples/bergamot_cli.cpp)
        target_link_libraries(breezly_bergamot_cli PRIVATE Breezly::Bergamot)
        breezly_warnings(breezly_bergamot_cli)
    endif()
endif()

if(BREEZLY_INSTALL)
    set(_breezly_install_targets breezly)
    set(_breezly_install_engine_headers OFF)

    if(BREEZLY_BUILD_BERGAMOT_ENGINE OR BREEZLY_BUILD_MLKIT_ENGINE)
        list(APPEND _breezly_install_targets breezly_engine_common)
        set(_breezly_install_engine_headers ON)
    endif()
    if(BREEZLY_BUILD_BERGAMOT_ENGINE)
        if(BREEZLY_BERGAMOT_SDK_DIR)
            message(STATUS
                "BREEZLY_INSTALL: skipping export of breezly_bergamot when linked against "
                "in-tree BREEZLY_BERGAMOT_SDK_DIR")
        else()
            list(APPEND _breezly_install_targets breezly_bergamot)
        endif()
    endif()
    if(BREEZLY_BUILD_MLKIT_ENGINE)
        list(APPEND _breezly_install_targets breezly_mlkit)
    endif()
    if(BREEZLY_BUILD_C_API)
        list(APPEND _breezly_install_targets breezly_c)
        if(BREEZLY_BUILD_SHARED)
            list(APPEND _breezly_install_targets breezly_c_shared)
        endif()
    endif()

    set_target_properties(breezly PROPERTIES EXPORT_NAME Core)
    if(TARGET breezly_engine_common)
        set_target_properties(breezly_engine_common PROPERTIES EXPORT_NAME EngineCommon)
    endif()
    if(TARGET breezly_bergamot)
        set_target_properties(breezly_bergamot PROPERTIES EXPORT_NAME Bergamot)
    endif()
    if(TARGET breezly_mlkit)
        set_target_properties(breezly_mlkit PROPERTIES EXPORT_NAME MlKit)
    endif()
    if(TARGET breezly_c)
        set_target_properties(breezly_c PROPERTIES EXPORT_NAME C)
    endif()
    if(TARGET breezly_c_shared)
        set_target_properties(breezly_c_shared PROPERTIES EXPORT_NAME CShared)
    endif()

    install(TARGETS ${_breezly_install_targets}
        EXPORT BreezlyTargets
        ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}"
        LIBRARY DESTINATION "${CMAKE_INSTALL_LIBDIR}"
        RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}"
    )

    install(DIRECTORY src/breezly
        DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}"
        FILES_MATCHING
        PATTERN "*.hpp"
        PATTERN "*.h"
        PATTERN "translation_pipeline.hpp" EXCLUDE
    )
    if(_breezly_install_engine_headers)
        install(DIRECTORY engines/include/breezly/engines/common
            DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}/breezly/engines"
            FILES_MATCHING PATTERN "*.hpp" PATTERN "*.h"
        )
        if(BREEZLY_BUILD_BERGAMOT_ENGINE AND NOT BREEZLY_BERGAMOT_SDK_DIR)
            install(DIRECTORY engines/include/breezly/engines/bergamot
                DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}/breezly/engines"
                FILES_MATCHING PATTERN "*.hpp" PATTERN "*.h"
            )
        endif()
        if(BREEZLY_BUILD_MLKIT_ENGINE)
            set(_breezly_mlkit_header_excludes "")
            if(NOT BREEZLY_MLKIT_ANDROID_JNI)
                list(APPEND _breezly_mlkit_header_excludes
                    PATTERN "mlkit_android_jni_bridge.hpp" EXCLUDE)
            endif()
            if(NOT BREEZLY_MLKIT_IOS_OBJCXX)
                list(APPEND _breezly_mlkit_header_excludes
                    PATTERN "mlkit_ios_bridge.hpp" EXCLUDE)
            endif()
            install(DIRECTORY engines/include/breezly/engines/mlkit
                DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}/breezly/engines"
                FILES_MATCHING PATTERN "*.hpp" PATTERN "*.h"
                ${_breezly_mlkit_header_excludes}
            )
        endif()
    endif()
    if(BREEZLY_BUILD_C_API)
        install(FILES bindings/c/breezly.h
            DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}"
        )
    endif()

    install(EXPORT BreezlyTargets
        FILE BreezlyTargets.cmake
        NAMESPACE Breezly::
        DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/Breezly"
    )

    if(BREEZLY_BUILD_MLKIT_ENGINE AND BREEZLY_MLKIT_ANDROID_JNI AND NOT ANDROID)
        set(_breezly_config_jni_find "find_dependency(JNI)
")
        set(_breezly_config_jni_target
            "if(TARGET Breezly::MlKit AND JNI_INCLUDE_DIRS)
"
            "    target_include_directories(Breezly::MlKit INTERFACE \${JNI_INCLUDE_DIRS})
"
            "endif()
")
        string(CONCAT _breezly_config_jni_target ${_breezly_config_jni_target})
    else()
        set(_breezly_config_jni_find "")
        set(_breezly_config_jni_target "")
    endif()

    configure_package_config_file(
        "${CMAKE_CURRENT_SOURCE_DIR}/cmake/BreezlyConfig.cmake.in"
        "${CMAKE_CURRENT_BINARY_DIR}/BreezlyConfig.cmake"
        INSTALL_DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/Breezly"
    )
    if(PROJECT_VERSION_MAJOR EQUAL 0)
        set(_breezly_version_compat SameMinorVersion)
    else()
        set(_breezly_version_compat SameMajorVersion)
    endif()
    write_basic_package_version_file(
        "${CMAKE_CURRENT_BINARY_DIR}/BreezlyConfigVersion.cmake"
        VERSION ${PROJECT_VERSION}
        COMPATIBILITY ${_breezly_version_compat}
    )
    install(FILES
        "${CMAKE_CURRENT_BINARY_DIR}/BreezlyConfig.cmake"
        "${CMAKE_CURRENT_BINARY_DIR}/BreezlyConfigVersion.cmake"
        DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/Breezly"
    )

    if(BREEZLY_BUILD_C_API AND BREEZLY_BUILD_SHARED)
        if(IS_ABSOLUTE "${CMAKE_INSTALL_LIBDIR}")
            set(_breezly_pc_prefix "${CMAKE_INSTALL_PREFIX}")
            set(_breezly_pc_libdir "${CMAKE_INSTALL_LIBDIR}")
        else()
            file(RELATIVE_PATH _breezly_pc_rel_prefix
                "${CMAKE_INSTALL_PREFIX}/${CMAKE_INSTALL_LIBDIR}/pkgconfig"
                "${CMAKE_INSTALL_PREFIX}"
            )
            string(REGEX REPLACE "/$" "" _breezly_pc_rel_prefix "${_breezly_pc_rel_prefix}")
            set(_breezly_pc_prefix "\${pcfiledir}/${_breezly_pc_rel_prefix}")
            set(_breezly_pc_libdir "\${prefix}/${CMAKE_INSTALL_LIBDIR}")
        endif()
        if(IS_ABSOLUTE "${CMAKE_INSTALL_INCLUDEDIR}")
            set(_breezly_pc_includedir "${CMAKE_INSTALL_INCLUDEDIR}")
        else()
            set(_breezly_pc_includedir "\${prefix}/${CMAKE_INSTALL_INCLUDEDIR}")
        endif()
        if(WIN32)
            set(_breezly_pc_lib_name "breezly_c_dll")
        else()
            set(_breezly_pc_lib_name "breezly_c")
        endif()
        set(_breezly_pc_cflags_extra " -DBREEZLY_C_SHARED")
        configure_file(
            "${CMAKE_CURRENT_SOURCE_DIR}/cmake/breezly_c.pc.in"
            "${CMAKE_CURRENT_BINARY_DIR}/breezly_c.pc"
            @ONLY
        )
        install(FILES "${CMAKE_CURRENT_BINARY_DIR}/breezly_c.pc"
            DESTINATION "${CMAKE_INSTALL_LIBDIR}/pkgconfig"
        )
    endif()
endif()

# Explicit developer targets: normal builds never modify source files.
if(PROJECT_IS_TOP_LEVEL)
    find_program(CLANG_FORMAT_EXECUTABLE NAMES clang-format clang-format-22 clang-format-21 clang-format-20 clang-format-19 clang-format-18 clang-format-17 clang-format-16)
    file(GLOB_RECURSE BREEZLY_FORMAT_FILES CONFIGURE_DEPENDS
        "${PROJECT_SOURCE_DIR}/src/*.hpp" "${PROJECT_SOURCE_DIR}/src/*.h"
        "${PROJECT_SOURCE_DIR}/src/*.cpp" "${PROJECT_SOURCE_DIR}/src/*.c"
        "${PROJECT_SOURCE_DIR}/engines/*.hpp" "${PROJECT_SOURCE_DIR}/engines/*.h"
        "${PROJECT_SOURCE_DIR}/engines/*.cpp" "${PROJECT_SOURCE_DIR}/engines/*.c"
        "${PROJECT_SOURCE_DIR}/engines/*.mm"
        "${PROJECT_SOURCE_DIR}/bindings/*.hpp" "${PROJECT_SOURCE_DIR}/bindings/*.h"
        "${PROJECT_SOURCE_DIR}/bindings/*.cpp" "${PROJECT_SOURCE_DIR}/bindings/*.c"
        "${PROJECT_SOURCE_DIR}/benchmarks/*.hpp" "${PROJECT_SOURCE_DIR}/benchmarks/*.cpp"
        "${PROJECT_SOURCE_DIR}/examples/*.hpp" "${PROJECT_SOURCE_DIR}/examples/*.cpp"
        "${PROJECT_SOURCE_DIR}/tests/*.hpp" "${PROJECT_SOURCE_DIR}/tests/*.h"
        "${PROJECT_SOURCE_DIR}/tests/*.cpp" "${PROJECT_SOURCE_DIR}/tests/*.c"
        "${PROJECT_SOURCE_DIR}/fuzz/*.hpp" "${PROJECT_SOURCE_DIR}/fuzz/*.cpp")
    if(CLANG_FORMAT_EXECUTABLE)
        add_custom_target(format
            COMMAND "${CLANG_FORMAT_EXECUTABLE}" --style=file -i ${BREEZLY_FORMAT_FILES}
            VERBATIM COMMENT "Formatting C/C++ sources")
        add_custom_target(format-check
            COMMAND "${CLANG_FORMAT_EXECUTABLE}" --style=file --dry-run --Werror ${BREEZLY_FORMAT_FILES}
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
