cmake_minimum_required(VERSION 3.16)

project(tcp_chat_server LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

set(SANITIZE "none" CACHE STRING "Sanitizer to use: none, address, or thread")
set_property(CACHE SANITIZE PROPERTY STRINGS none address thread)

add_executable(tcp_chat_server
    src/main.cpp
    src/protocol.cpp
    src/server.cpp
    src/socket_util.cpp
    src/thread_pool.cpp
)
target_compile_options(tcp_chat_server PRIVATE -Wall -Wextra)
find_package(Threads REQUIRED)
target_link_libraries(tcp_chat_server PRIVATE Threads::Threads)

add_executable(simple_client
    tools/simple_client.cpp
    src/protocol.cpp
    src/socket_util.cpp
)
target_include_directories(simple_client PRIVATE src)
target_compile_options(simple_client PRIVATE -Wall -Wextra)
target_link_libraries(simple_client PRIVATE Threads::Threads)

add_executable(load_client
    tools/load_client.cpp
    src/protocol.cpp
    src/socket_util.cpp
)
target_include_directories(load_client PRIVATE src)
target_compile_options(load_client PRIVATE -Wall -Wextra)
target_link_libraries(load_client PRIVATE Threads::Threads)

if(SANITIZE STREQUAL "address")
    target_compile_options(tcp_chat_server PRIVATE -fsanitize=address)
    target_link_options(tcp_chat_server PRIVATE -fsanitize=address)
    target_compile_options(simple_client PRIVATE -fsanitize=address)
    target_link_options(simple_client PRIVATE -fsanitize=address)
    target_compile_options(load_client PRIVATE -fsanitize=address)
    target_link_options(load_client PRIVATE -fsanitize=address)
elseif(SANITIZE STREQUAL "thread")
    target_compile_options(tcp_chat_server PRIVATE -fsanitize=thread)
    target_link_options(tcp_chat_server PRIVATE -fsanitize=thread)
    target_compile_options(simple_client PRIVATE -fsanitize=thread)
    target_link_options(simple_client PRIVATE -fsanitize=thread)
    target_compile_options(load_client PRIVATE -fsanitize=thread)
    target_link_options(load_client PRIVATE -fsanitize=thread)
elseif(NOT SANITIZE STREQUAL "none")
    message(FATAL_ERROR "SANITIZE must be one of: none, address, thread")
endif()

include(CTest)
if(BUILD_TESTING)
    include(FetchContent)
    FetchContent_Declare(
        googletest
        URL https://github.com/google/googletest/archive/refs/tags/v1.14.0.zip
    )
    FetchContent_MakeAvailable(googletest)

    add_executable(protocol_test
        tests/protocol_test.cpp
        src/protocol.cpp
    )
    target_include_directories(protocol_test PRIVATE src)
    target_compile_options(protocol_test PRIVATE -Wall -Wextra)
    target_link_libraries(protocol_test PRIVATE GTest::gtest_main)

    include(GoogleTest)
    gtest_discover_tests(protocol_test)

    add_executable(thread_pool_test
        tests/thread_pool_test.cpp
        src/thread_pool.cpp
    )
    target_include_directories(thread_pool_test PRIVATE src)
    target_compile_options(thread_pool_test PRIVATE -Wall -Wextra)
    target_link_libraries(thread_pool_test PRIVATE Threads::Threads)
    add_test(NAME thread_pool_test COMMAND thread_pool_test)

    add_executable(all_tests
        tests/all_tests.cpp
        src/protocol.cpp
        src/server.cpp
        src/socket_util.cpp
        src/thread_pool.cpp
    )
    target_include_directories(all_tests PRIVATE src)
    target_compile_options(all_tests PRIVATE -Wall -Wextra)
    target_link_libraries(all_tests PRIVATE Threads::Threads)
    add_test(NAME all_tests COMMAND all_tests)

    if(SANITIZE STREQUAL "address")
        target_compile_options(thread_pool_test PRIVATE -fsanitize=address)
        target_link_options(thread_pool_test PRIVATE -fsanitize=address)
        target_compile_options(all_tests PRIVATE -fsanitize=address)
        target_link_options(all_tests PRIVATE -fsanitize=address)
    elseif(SANITIZE STREQUAL "thread")
        target_compile_options(thread_pool_test PRIVATE -fsanitize=thread)
        target_link_options(thread_pool_test PRIVATE -fsanitize=thread)
        target_compile_options(all_tests PRIVATE -fsanitize=thread)
        target_link_options(all_tests PRIVATE -fsanitize=thread)
    endif()
endif()
