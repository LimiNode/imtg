add_library(imtg_guardian_application STATIC Application.cpp configuration.cpp)
target_link_libraries(imtg_guardian_application PUBLIC imtg::moderation imtg::telegram_transport)
target_compile_features(imtg_guardian_application PUBLIC cxx_std_17)

function(guardian_executable target)
    target_link_libraries(${target} PRIVATE imtg_guardian_application)
    if(MSVC)
        target_compile_options(${target} PRIVATE /utf-8)
    endif()
    if(IMTG_KURLYK_RUNTIME_DLLS OR IMTG_CRYPTO_DLL)
        add_custom_command(TARGET ${target} POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different ${IMTG_KURLYK_RUNTIME_DLLS} ${IMTG_CRYPTO_DLL}
                $<TARGET_FILE_DIR:${target}>)
    endif()
endfunction()

if(IMTG_BUILD_GUARDIAN_BOT)
    add_executable(guardian-bot main.cpp operations.cpp)
    guardian_executable(guardian-bot)
    # This executable includes LogIt++ 1.0.2 directly. Its path API expects
    # the C++17 std::string result of filesystem::path::u8string().
    set_target_properties(guardian-bot PROPERTIES
        CXX_STANDARD 17 CXX_STANDARD_REQUIRED YES CXX_EXTENSIONS OFF)
    target_compile_definitions(guardian-bot PRIVATE KURLYK_AUTO_INIT=0)
    target_link_libraries(guardian-bot PRIVATE imtg::telegram_kurlyk imtg::mdbx
        imtg_kurlyk_private_dependency log-it-cpp::log-it-cpp)
endif()

if(BUILD_TESTING)
    add_executable(imtg_guardian_application_tests offline_tests.cpp)
    guardian_executable(imtg_guardian_application_tests)
    if(IMTG_BUILD_MDBX)
        target_sources(imtg_guardian_application_tests PRIVATE operations.cpp)
        target_compile_definitions(imtg_guardian_application_tests PRIVATE IMTG_TEST_MDBX=1)
        target_link_libraries(imtg_guardian_application_tests PRIVATE imtg::mdbx)
    endif()
    target_include_directories(imtg_guardian_application_tests PRIVATE "${PROJECT_SOURCE_DIR}/tests")
    add_test(NAME imtg_guardian_application_tests COMMAND imtg_guardian_application_tests)
    set_tests_properties(imtg_guardian_application_tests PROPERTIES TIMEOUT 60)
    add_test(NAME imtg_guardian_application_backlog COMMAND imtg_guardian_application_tests --backlog)
    set_tests_properties(imtg_guardian_application_backlog PROPERTIES TIMEOUT 120)
    if(IMTG_BUILD_GUARDIAN_BOT)
        add_test(NAME imtg_guardian_invalid_config COMMAND ${CMAKE_COMMAND}
            "-DGUARDIAN_EXECUTABLE=$<TARGET_FILE:guardian-bot>" -P "${CMAKE_CURRENT_SOURCE_DIR}/invalid_config.cmake")
        add_test(NAME imtg_guardian_offline_cli COMMAND ${CMAKE_COMMAND}
            "-DGUARDIAN_EXECUTABLE=$<TARGET_FILE:guardian-bot>"
            "-DGUARDIAN_FIXTURE=$<TARGET_FILE:imtg_guardian_application_tests>"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/offline_cli.cmake")
        set_tests_properties(imtg_guardian_offline_cli PROPERTIES TIMEOUT 60)
    endif()
endif()
