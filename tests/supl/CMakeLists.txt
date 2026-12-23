add_executable(supl_tests
    main.cpp
    jer.cpp
)
target_include_directories(supl_tests PRIVATE "${CMAKE_SOURCE_DIR}/dependency/supl")
target_link_libraries(supl_tests PRIVATE
    dependency::supl
    dependency::lpp
    dependency::scheduler
    dependency::jer
    dependency::loglet
    dependency::time
    dependency::core
    asn1::generated::supl
    asn1::helper
    test_utils
    doctest::doctest
)
target_compile_options(supl_tests PRIVATE -fsanitize=address -g)
target_link_options(supl_tests PRIVATE -fsanitize=address)
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU")
    # external_warnings.hpp uses clang-only warning names
    target_compile_options(supl_tests PRIVATE -Wno-pragmas)
endif()

add_test(NAME supl_tests COMMAND supl_tests --no-skip)
set_tests_properties(supl_tests PROPERTIES LABELS "supl")
