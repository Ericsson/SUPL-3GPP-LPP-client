add_executable(lpp_tests
    main.cpp
    horizontal_accuracy.cpp
    jer.cpp
)
target_link_libraries(lpp_tests PRIVATE 
    dependency::lpp
    dependency::core
    dependency::supl
    dependency::scheduler
    dependency::loglet
    asn1::generated::lpp
    test_utils
    doctest::doctest
)
target_compile_options(lpp_tests PRIVATE -fsanitize=address -g)
target_link_options(lpp_tests PRIVATE -fsanitize=address)
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU")
    # external_warnings.hpp uses clang-only warning names
    target_compile_options(lpp_tests PRIVATE -Wno-pragmas)
endif()

add_test(NAME lpp_tests COMMAND lpp_tests --no-skip)
set_tests_properties(lpp_tests PROPERTIES LABELS "lpp")
