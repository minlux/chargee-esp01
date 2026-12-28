# Host-Tests fuer die plattformunabhaengigen Module (main/modbus), ohne SDK.
#
#   cmake -S test -B build-test && cmake --build build-test && ctest --test-dir build-test --output-on-failure
cmake_minimum_required(VERSION 3.16)
project(chargee_test C)

set(CMAKE_C_STANDARD 99)
add_compile_options(-Wall -Wextra -Werror)

set(MODBUS_DIR ${CMAKE_CURRENT_SOURCE_DIR}/../main/modbus)

add_executable(test_abl_ascii test_abl_ascii.c ${MODBUS_DIR}/abl_ascii.c)
target_include_directories(test_abl_ascii PRIVATE ${MODBUS_DIR})

enable_testing()
add_test(NAME abl_ascii COMMAND test_abl_ascii)
