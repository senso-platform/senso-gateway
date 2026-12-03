cmake_minimum_required(VERSION 3.16)
project(iot-id-service VERSION 0.1.0 LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
option(IOTID_REQUIRE_MQTT "Require MQTT relay and broker auth plugin" OFF)
find_package(Threads REQUIRED)
find_package(OpenSSL REQUIRED)
find_package(SQLite3 REQUIRED)
find_package(Boost 1.71 REQUIRED)
# Qt Core is optional: Qt Creator/Qt 5.14.2 can be used, while headless gateways
# can build the same service without installing Qt runtime libraries.
find_package(Qt5 5.14 COMPONENTS Core QUIET)
find_package(PkgConfig REQUIRED)
pkg_check_modules(JSONC REQUIRED IMPORTED_TARGET json-c)
pkg_check_modules(MOSQUITTO QUIET IMPORTED_TARGET libmosquitto)

add_library(iot-id-core
    src/domain/Device.cpp
    src/domain/LifecyclePolicy.cpp
    src/application/DeviceService.cpp
    src/infrastructure/SqliteDeviceRepository.cpp
    src/infrastructure/CredentialManager.cpp
    src/infrastructure/AppConfig.cpp
)
target_include_directories(iot-id-core PUBLIC src ${Boost_INCLUDE_DIRS})
target_link_libraries(iot-id-core PUBLIC SQLite::SQLite3 OpenSSL::Crypto PkgConfig::JSONC Threads::Threads)
if(Qt5Core_FOUND)
    target_link_libraries(iot-id-core PUBLIC Qt5::Core)
    target_compile_definitions(iot-id-core PRIVATE IOTID_WITH_QT=1)
    message(STATUS "Qt Core found: UUID generation uses Qt")
else()
    message(STATUS "Qt Core not found: using OpenSSL UUID generation")
endif()
target_compile_options(iot-id-core PRIVATE -Wall -Wextra -Wpedantic)

add_executable(iot-id-service src/main.cpp src/http/HttpServer.cpp)
target_link_libraries(iot-id-service PRIVATE iot-id-core OpenSSL::SSL OpenSSL::Crypto Threads::Threads)
target_compile_definitions(iot-id-service PRIVATE BOOST_ERROR_CODE_HEADER_ONLY BOOST_SYSTEM_NO_LIB)
if(MOSQUITTO_FOUND)
    target_sources(iot-id-service PRIVATE src/mqtt/MqttBridge.cpp)
    target_link_libraries(iot-id-service PRIVATE PkgConfig::MOSQUITTO)
    target_compile_definitions(iot-id-service PRIVATE IOTID_HAVE_MQTT=1)
    message(STATUS "MQTT bridge enabled (libmosquitto found)")
else()
    message(WARNING "libmosquitto-dev not found: MQTT bridge disabled; install it and reconfigure")
endif()
target_compile_options(iot-id-service PRIVATE -Wall -Wextra -Wpedantic)

# Broker-side adapter for Mosquitto 2.x plugin API v5.
# mosquitto-dev installs the *broker* headers; libmosquitto-dev alone does not.
find_path(MOSQUITTO_BROKER_INCLUDE_DIR mosquitto_plugin.h)
find_path(MOSQUITTO_BROKER_API_INCLUDE_DIR mosquitto_broker.h)
pkg_check_modules(CURL QUIET IMPORTED_TARGET libcurl)
if(MOSQUITTO_BROKER_INCLUDE_DIR AND MOSQUITTO_BROKER_API_INCLUDE_DIR AND CURL_FOUND)
    add_library(iotid-mosquitto-auth MODULE src/mosquitto/IotIdAuthPlugin.cpp)
    target_include_directories(iotid-mosquitto-auth PRIVATE
        ${MOSQUITTO_BROKER_INCLUDE_DIR} ${MOSQUITTO_BROKER_API_INCLUDE_DIR})
    target_link_libraries(iotid-mosquitto-auth PRIVATE
        PkgConfig::CURL PkgConfig::JSONC OpenSSL::Crypto)
    target_compile_options(iotid-mosquitto-auth PRIVATE -Wall -Wextra -Wpedantic)
    set_target_properties(iotid-mosquitto-auth PROPERTIES PREFIX "" OUTPUT_NAME "iotid-mosquitto-auth")
    message(STATUS "Mosquitto IoT-ID authentication plugin enabled")
else()
    message(STATUS "Mosquitto auth plugin unavailable: install mosquitto-dev and libcurl4-openssl-dev")
endif()

if(IOTID_REQUIRE_MQTT AND (NOT MOSQUITTO_FOUND OR NOT TARGET iotid-mosquitto-auth))
    message(FATAL_ERROR "Full MQTT build requires libmosquitto-dev, mosquitto-dev and libcurl4-openssl-dev")
endif()

install(TARGETS iot-id-service RUNTIME DESTINATION bin)

include(CTest)
if(BUILD_TESTING)
    add_executable(iot-id-unit-tests tests/unit.cpp)
    target_link_libraries(iot-id-unit-tests PRIVATE iot-id-core)
    target_compile_options(iot-id-unit-tests PRIVATE -Wall -Wextra -Wpedantic)
    add_test(NAME iotid_unit COMMAND iot-id-unit-tests)

    find_package(Python3 COMPONENTS Interpreter REQUIRED)
    add_test(NAME http_integration
        COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration.py
            --binary $<TARGET_FILE:iot-id-service>)
    add_test(NAME https_integration
        COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration.py
            --binary $<TARGET_FILE:iot-id-service> --tls)
    set_tests_properties(http_integration https_integration PROPERTIES TIMEOUT 90)
    if(MOSQUITTO_FOUND)
        find_program(MOSQUITTO_BROKER mosquitto)
        find_program(MOSQUITTO_PUB mosquitto_pub)
        find_program(MOSQUITTO_SUB mosquitto_sub)
        if(MOSQUITTO_BROKER AND MOSQUITTO_PUB AND MOSQUITTO_SUB)
            add_test(NAME mqtt_transport_integration
                COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/mqtt_integration.py
                    --binary $<TARGET_FILE:iot-id-service>)
            set_tests_properties(mqtt_transport_integration PROPERTIES TIMEOUT 50)
            if(TARGET iotid-mosquitto-auth)
                add_test(NAME mqtt_broker_auth_integration
                    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/mqtt_broker_auth.py
                        --binary $<TARGET_FILE:iot-id-service>
                        --plugin $<TARGET_FILE:iotid-mosquitto-auth>)
                set_tests_properties(mqtt_broker_auth_integration PROPERTIES TIMEOUT 90)
            endif()
        else()
            if(IOTID_REQUIRE_MQTT)
                message(FATAL_ERROR "Full MQTT tests require mosquitto and mosquitto-clients")
            endif()
            message(STATUS "Mosquitto broker/clients not installed: MQTT transport test unavailable")
        endif()
    endif()
endif()
