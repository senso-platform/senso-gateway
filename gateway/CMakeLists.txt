cmake_minimum_required(VERSION 3.16)
project(senso_gateway LANGUAGES CXX)
get_filename_component(PROJECT_ROOT_DIR "${CMAKE_CURRENT_SOURCE_DIR}/.." ABSOLUTE)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
include(CTest)
find_package(PkgConfig REQUIRED)
find_package(SQLite3 REQUIRED)
add_library(senso-outbox src/outbox.cpp)
target_include_directories(senso-outbox PUBLIC src)
target_link_libraries(senso-outbox PUBLIC SQLite::SQLite3)
target_compile_options(senso-outbox PRIVATE -Wall -Wextra -Wpedantic)
add_library(senso-status src/status.cpp)
target_include_directories(senso-status PUBLIC src)
target_link_libraries(senso-status PUBLIC ids-core senso-outbox)
target_compile_options(senso-status PRIVATE -Wall -Wextra -Wpedantic)
pkg_check_modules(CURL REQUIRED IMPORTED_TARGET libcurl)
option(SENSO_ENABLE_MQTT "Enable local Mosquitto subscriber" ON)
add_executable(senso-gateway src/main.cpp src/registry.cpp)
target_link_libraries(senso-gateway PRIVATE ids-core PkgConfig::CURL senso-outbox)
if(SENSO_ENABLE_MQTT)
  pkg_check_modules(MOSQUITTO REQUIRED IMPORTED_TARGET libmosquitto>=2.0)
  target_sources(senso-gateway PRIVATE src/mqtt_input.cpp)
  target_link_libraries(senso-gateway PRIVATE PkgConfig::MOSQUITTO)
  target_compile_definitions(senso-gateway PRIVATE SENSO_WITH_MQTT)
  add_executable(senso-platform-sender src/platform_sender.cpp)
  target_link_libraries(senso-platform-sender PRIVATE senso-status PkgConfig::MOSQUITTO)
  target_compile_options(senso-platform-sender PRIVATE -Wall -Wextra -Wpedantic)
endif()
target_compile_options(senso-gateway PRIVATE -Wall -Wextra -Wpedantic)
set(IOTID_EXECUTABLE "$<TARGET_FILE:iot-id-service>")
if(BUILD_TESTING)
  find_package(Python3 REQUIRED COMPONENTS Interpreter)
  add_test(NAME gateway_adapter COMMAND ${CMAKE_COMMAND} -E env --unset=SENSO_OUTBOX_DB ${Python3_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/adapter.py $<TARGET_FILE:senso-gateway>
    ${PROJECT_ROOT_DIR}/config/profiles.json "${PLATFORM_CONTRACTS_DIR}")
endif()

if(BUILD_TESTING AND IOTID_EXECUTABLE)
  add_test(NAME gateway_live_registry COMMAND ${CMAKE_COMMAND} -E env --unset=SENSO_OUTBOX_DB ${Python3_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/live_registry.py "${IOTID_EXECUTABLE}"
    $<TARGET_FILE:senso-gateway> ${PROJECT_ROOT_DIR}/config/profiles.json)
  set_tests_properties(gateway_live_registry PROPERTIES TIMEOUT 30)
endif()

if(BUILD_TESTING)
  add_executable(senso-outbox-test tests/outbox.cpp)
  target_link_libraries(senso-outbox-test PRIVATE senso-outbox)
  add_test(NAME gateway_outbox COMMAND senso-outbox-test)
  add_test(NAME gateway_outbox_integration COMMAND ${Python3_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/outbox_integration.py $<TARGET_FILE:senso-gateway>
    ${PROJECT_ROOT_DIR}/config/profiles.json)
endif()

if(BUILD_TESTING)
  add_executable(senso-status-test tests/status.cpp)
  target_link_libraries(senso-status-test PRIVATE senso-status)
  add_test(NAME gateway_status_contract COMMAND ${Python3_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/status.py $<TARGET_FILE:senso-status-test>
    "${PLATFORM_CONTRACTS_DIR}")
endif()

if(BUILD_TESTING AND IOTID_EXECUTABLE)
  add_test(NAME gateway_inventory COMMAND ${Python3_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/inventory.py "${IOTID_EXECUTABLE}"
    $<TARGET_FILE:senso-gateway> ${PROJECT_ROOT_DIR}/config/profiles.json
    "${PLATFORM_CONTRACTS_DIR}")
  set_tests_properties(gateway_inventory PROPERTIES TIMEOUT 30)
endif()
