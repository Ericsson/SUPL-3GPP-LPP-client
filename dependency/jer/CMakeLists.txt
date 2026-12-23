
add_library(dependency_jer
    "encode.cpp"
    "copy.cpp"
    "redact.cpp"
)
add_library(dependency::jer ALIAS dependency_jer)
target_include_directories(dependency_jer PUBLIC "include/")
target_link_libraries(dependency_jer PUBLIC asn1::skeleton)
target_link_libraries(dependency_jer PUBLIC dependency::core)

setup_target(dependency_jer)
