add_executable(service-restart-tracker-test
    service_restart_tracker_test.cpp)

target_include_directories(service-restart-tracker-test PRIVATE
    ${PROJECT_SOURCE_DIR}/frame)

add_test(NAME service-restart-tracker
    COMMAND service-restart-tracker-test)

find_package(Qt6 REQUIRED COMPONENTS Core)
add_executable(battery-health-test battery_health_test.cpp)
target_include_directories(battery-health-test PRIVATE ${PROJECT_SOURCE_DIR}/plugins/power)
target_link_libraries(battery-health-test PRIVATE Qt6::Core)
add_test(NAME battery-health COMMAND battery-health-test)
