# CMake generated Testfile for 
# Source directory: /home/aresvlone/Downloads/Projects/TCP Server
# Build directory: /home/aresvlone/Downloads/Projects/TCP Server/build-asan-ubsan
# 
# This file includes the relevant testing commands required for 
# testing this directory and lists subdirectories to be tested as well.
include("/home/aresvlone/Downloads/Projects/TCP Server/build-asan-ubsan/protocol_test[1]_include.cmake")
add_test(thread_pool_test "/home/aresvlone/Downloads/Projects/TCP Server/build-asan-ubsan/thread_pool_test")
set_tests_properties(thread_pool_test PROPERTIES  _BACKTRACE_TRIPLES "/home/aresvlone/Downloads/Projects/TCP Server/CMakeLists.txt;86;add_test;/home/aresvlone/Downloads/Projects/TCP Server/CMakeLists.txt;0;")
add_test(all_tests "/home/aresvlone/Downloads/Projects/TCP Server/build-asan-ubsan/all_tests")
set_tests_properties(all_tests PROPERTIES  _BACKTRACE_TRIPLES "/home/aresvlone/Downloads/Projects/TCP Server/CMakeLists.txt;98;add_test;/home/aresvlone/Downloads/Projects/TCP Server/CMakeLists.txt;0;")
subdirs("_deps/googletest-build")
