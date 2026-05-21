# Shim: satisfies find_package(eclipse-paho-mqtt-c) when paho-mqtt-c is
# already present in the build tree via FetchContent.
# paho-mqtt-cpp calls find_package(eclipse-paho-mqtt-c REQUIRED) before building;
# this module creates the expected eclipse-paho-mqtt-c:: namespaced aliases
# from the raw targets that FetchContent_MakeAvailable(paho-mqtt-c) adds.

if(eclipse-paho-mqtt-c_FOUND)
    return()
endif()

if(TARGET paho-mqtt3a-static)
    if(NOT TARGET eclipse-paho-mqtt-c::paho-mqtt3a-static)
        add_library(eclipse-paho-mqtt-c::paho-mqtt3a-static ALIAS paho-mqtt3a-static)
    endif()
endif()

if(TARGET paho-mqtt3as-static)
    if(NOT TARGET eclipse-paho-mqtt-c::paho-mqtt3as-static)
        add_library(eclipse-paho-mqtt-c::paho-mqtt3as-static ALIAS paho-mqtt3as-static)
    endif()
endif()

if(TARGET paho-mqtt3a)
    if(NOT TARGET eclipse-paho-mqtt-c::paho-mqtt3a)
        add_library(eclipse-paho-mqtt-c::paho-mqtt3a ALIAS paho-mqtt3a)
    endif()
endif()

if(TARGET paho-mqtt3as)
    if(NOT TARGET eclipse-paho-mqtt-c::paho-mqtt3as)
        add_library(eclipse-paho-mqtt-c::paho-mqtt3as ALIAS paho-mqtt3as)
    endif()
endif()

set(eclipse-paho-mqtt-c_FOUND TRUE)
