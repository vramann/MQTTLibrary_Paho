cmake_minimum_required(VERSION 3.22)

function(add_mqtt_example name)
    add_executable(${name} ${name}/main.cpp)
    target_link_libraries(${name} PRIVATE mqtt_library)
    target_compile_features(${name} PRIVATE cxx_std_20)
    set_target_properties(${name} PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/examples"
    )
endfunction()

add_mqtt_example(single_publisher)
add_mqtt_example(single_subscriber)
