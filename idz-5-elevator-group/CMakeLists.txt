cmake_minimum_required(VERSION 3.16)
project(elevator_group_udp C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)

add_library(elevator_common STATIC
    src/interruption.c
    src/logger.c
    src/options.c
    src/udp_common.c
)
target_compile_options(elevator_common PRIVATE -Wall -Wextra -Wpedantic)

add_executable(elevator
    src/server_main.c
    src/actions.c
    src/dispatcher.c
    src/input.c
    src/lift.c
    src/person.c
    src/route.c
    src/service.c
    src/statistics.c
)
add_library(elevator_client STATIC src/udp_client.c)
target_link_libraries(elevator_client PUBLIC elevator_common)
target_compile_options(elevator_client PRIVATE -Wall -Wextra -Wpedantic)

add_executable(elevator_passenger src/passenger_main.c)
add_executable(elevator_monitor src/monitor_main.c)
foreach(target elevator elevator_passenger elevator_monitor)
    target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic)
endforeach()
target_link_libraries(elevator PRIVATE elevator_common)
target_link_libraries(elevator_passenger PRIVATE elevator_client)
target_link_libraries(elevator_monitor PRIVATE elevator_client)

include(CTest)
if(BUILD_TESTING)
    find_package(Python3 COMPONENTS Interpreter REQUIRED)
    foreach(scenario simple capacity-one opposite-directions same-floor
            different-initial-floors many-passengers simultaneous-calls
            dispatcher-retry work-period reconnect observers packet-loss
            interrupt invalid-input server-timeout client-timeout history extreme-speed)
        add_test(NAME ${scenario}
            COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/run-tests.py
                --build-dir $<TARGET_FILE_DIR:elevator> --case ${scenario})
        set_tests_properties(${scenario} PROPERTIES TIMEOUT 35)
    endforeach()
endif()
