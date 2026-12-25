cmake_minimum_required(VERSION 3.23)

project(BokutachiIR_OpenLR2 VERSION 2.9.9)

configure_file(./src/version.cpp.in version.cpp)

find_package(cpr CONFIG REQUIRED)
find_package(nlohmann_json CONFIG REQUIRED)

if(CMAKE_SIZEOF_VOID_P EQUAL 8)
    set(ARCH_SUFFIX ".x64")
elseif(CMAKE_SIZEOF_VOID_P EQUAL 4)
    set(ARCH_SUFFIX ".x86")
else()
    message(FATAL_ERROR "Unsupported CMAKE_SIZEOF_VOID_P")
endif()
set(CONF_SUFFIX $<$<CONFIG:Debug>:_D>)

add_library(BokutachiIR SHARED)
set_target_properties(
    BokutachiIR
    PROPERTIES
        CXX_STANDARD 23
        OUTPUT_NAME "BokutachiIR${CONF_SUFFIX}${ARCH_SUFFIX}"
)
target_compile_definitions(BokutachiIR PUBLIC NOMINMAX WIN32_LEAN_AND_MEAN)
target_include_directories(BokutachiIR PUBLIC ./include/)
target_link_libraries(BokutachiIR PUBLIC cpr::cpr nlohmann_json::nlohmann_json)
target_sources(
    BokutachiIR
    PRIVATE ./src/BokutachiIR.cpp ${PROJECT_BINARY_DIR}/version.cpp
)
install(TARGETS BokutachiIR RUNTIME DESTINATION bin)
if(MSVC)
    install(FILES $<TARGET_PDB_FILE:BokutachiIR> DESTINATION bin)
endif()

enable_testing()

add_executable(tests)
set_target_properties(tests PROPERTIES CXX_STANDARD 23)
target_sources(tests PUBLIC ./src/tests.cpp)
target_link_libraries(tests PRIVATE BokutachiIR)
add_test(NAME tests COMMAND tests)

include(CPack)
