add_executable(jer_tests
    main.cpp
    jer.cpp
)
target_link_libraries(jer_tests PRIVATE
    dependency::jer
    dependency::core
    asn1::generated::supl
    test_utils
    doctest::doctest
)
target_compile_options(jer_tests PRIVATE -fsanitize=address -g)
target_link_options(jer_tests PRIVATE -fsanitize=address)
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU")
    # external_warnings.hpp uses clang-only warning names
    target_compile_options(jer_tests PRIVATE -Wno-pragmas)
endif()

add_test(NAME jer_tests COMMAND jer_tests --no-skip)
set_tests_properties(jer_tests PROPERTIES LABELS "jer")
