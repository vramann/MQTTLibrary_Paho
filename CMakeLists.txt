cmake_minimum_required(VERSION 3.22)
project(MqttLibrary VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# ── Build options ─────────────────────────────────────────────────────────────
option(MQTT_BUILD_TESTS     "Build unit and integration tests" ON)
option(MQTT_BUILD_EXAMPLES  "Build example applications"       ON)
option(MQTT_ENABLE_ASAN     "Enable AddressSanitizer"          OFF)
option(MQTT_ENABLE_TSAN     "Enable ThreadSanitizer"           OFF)
option(MQTT_ENABLE_UBSAN    "Enable UndefinedBehaviorSanitizer" OFF)

# ── Sanitizers ────────────────────────────────────────────────────────────────
if(MQTT_ENABLE_ASAN)
    add_compile_options(-fsanitize=address -fno-omit-frame-pointer)
    add_link_options(-fsanitize=address)
endif()
if(MQTT_ENABLE_TSAN)
    add_compile_options(-fsanitize=thread)
    add_link_options(-fsanitize=thread)
endif()
if(MQTT_ENABLE_UBSAN)
    add_compile_options(-fsanitize=undefined)
    add_link_options(-fsanitize=undefined)
endif()

# ── Compiler warnings ─────────────────────────────────────────────────────────
add_compile_options(
    -Wall -Wextra -Wpedantic
    -Wno-unused-parameter
    -Wconversion -Wshadow
)

# ── Dependencies via FetchContent ─────────────────────────────────────────────
include(FetchContent)
set(FETCHCONTENT_QUIET OFF)

# Eclipse Paho MQTT C (required by Paho C++)
FetchContent_Declare(paho-mqtt-c
    GIT_REPOSITORY https://github.com/eclipse/paho.mqtt.c.git
    GIT_TAG        v1.3.13
    GIT_SHALLOW    TRUE
)
set(PAHO_BUILD_STATIC      ON  CACHE BOOL "" FORCE)
set(PAHO_BUILD_SHARED      OFF CACHE BOOL "" FORCE)
set(PAHO_ENABLE_TESTING    OFF CACHE BOOL "" FORCE)
set(PAHO_BUILD_DOCUMENTATION OFF CACHE BOOL "" FORCE)
set(PAHO_WITH_SSL          ON  CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(paho-mqtt-c)

# Make the Findeclipse-paho-mqtt-c.cmake shim available so that paho-mqtt-cpp's
# find_package(eclipse-paho-mqtt-c) resolves the FetchContent-built targets.
list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")

# Eclipse Paho MQTT C++
FetchContent_Declare(paho-mqtt-cpp
    GIT_REPOSITORY https://github.com/eclipse/paho.mqtt.cpp.git
    GIT_TAG        v1.4.1
    GIT_SHALLOW    TRUE
)
set(PAHO_BUILD_STATIC      ON  CACHE BOOL "" FORCE)
set(PAHO_BUILD_SHARED      OFF CACHE BOOL "" FORCE)
set(PAHO_ENABLE_TESTING    OFF CACHE BOOL "" FORCE)

# paho-mqtt-cpp's cmake/CMakeLists.txt calls export() with paho-mqttpp3-static,
# which transitively depends on paho-mqtt3as-static.  When paho-mqtt-c comes
# from a sibling FetchContent, that target isn't in the PahoMqttCpp export set
# and CMake errors.  We stub the file before configuring the subdirectory.
FetchContent_GetProperties(paho-mqtt-cpp)
if(NOT paho-mqtt-cpp_POPULATED)
    FetchContent_Populate(paho-mqtt-cpp)
endif()
file(WRITE "${paho-mqtt-cpp_SOURCE_DIR}/cmake/CMakeLists.txt"
    "# Stubbed: install/export not needed in a FetchContent build.\n")
add_subdirectory("${paho-mqtt-cpp_SOURCE_DIR}" "${paho-mqtt-cpp_BINARY_DIR}")

# spdlog
FetchContent_Declare(spdlog
    GIT_REPOSITORY https://github.com/gabime/spdlog.git
    GIT_TAG        v1.14.1
    GIT_SHALLOW    TRUE
)
set(SPDLOG_BUILD_SHARED OFF CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(spdlog)

# nlohmann/json
FetchContent_Declare(nlohmann_json
    GIT_REPOSITORY https://github.com/nlohmann/json.git
    GIT_TAG        v3.11.3
    GIT_SHALLOW    TRUE
)
set(JSON_BuildTests OFF CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(nlohmann_json)

# yaml-cpp
FetchContent_Declare(yaml-cpp
    GIT_REPOSITORY https://github.com/jbeder/yaml-cpp.git
    GIT_TAG        0.8.0
    GIT_SHALLOW    TRUE
)
set(YAML_CPP_BUILD_TESTS   OFF CACHE BOOL "" FORCE)
set(YAML_CPP_BUILD_TOOLS   OFF CACHE BOOL "" FORCE)
set(YAML_CPP_BUILD_CONTRIB OFF CACHE BOOL "" FORCE)
set(YAML_CPP_INSTALL       OFF CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(yaml-cpp)

# ── System packages (must be found before targets that consume them) ──────────
find_package(OpenSSL REQUIRED)

# ── Library target ─────────────────────────────────────────────────────────────
file(GLOB_RECURSE MQTT_LIB_SOURCES CONFIGURE_DEPENDS
    src/*.cpp
)

add_library(mqtt_library STATIC ${MQTT_LIB_SOURCES})

target_include_directories(mqtt_library
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
)

target_link_libraries(mqtt_library
    PUBLIC
        paho-mqttpp3-static
        paho-mqtt3as-static
        spdlog::spdlog
        nlohmann_json::nlohmann_json
        yaml-cpp::yaml-cpp
    PRIVATE
        OpenSSL::SSL
        OpenSSL::Crypto
)

target_compile_features(mqtt_library PUBLIC cxx_std_20)

# ── Sub-projects ───────────────────────────────────────────────────────────────
if(MQTT_BUILD_EXAMPLES)
    add_subdirectory(examples)
endif()

if(MQTT_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()
