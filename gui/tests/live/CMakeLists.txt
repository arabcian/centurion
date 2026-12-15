# Live Health Center runner, built on its own: cmake -S gui/tests/live -B build-live && cmake --build build-live
cmake_minimum_required(VERSION 3.16)
project(centurion-health-live LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)
find_package(Qt6 REQUIRED COMPONENTS Core)
set(GUI ${CMAKE_CURRENT_SOURCE_DIR}/../..)
add_executable(health-live health_live.cpp
    ${GUI}/src/healthcenter.cpp ${GUI}/src/healthcenter_incidents.cpp ${GUI}/src/healthcenter_power.cpp
    ${GUI}/src/healthcenter_system.cpp ${GUI}/src/flightrec.cpp
    ${GUI}/src/diagreport.cpp ${GUI}/src/diagsources.cpp ${GUI}/src/advanceddiagnostics.cpp ${GUI}/src/evidencereports.cpp
    ${GUI}/src/componentreports.cpp ${GUI}/src/systemdiagnostics.cpp ${GUI}/src/diagnostictools.cpp ${GUI}/src/eventinfo.cpp
    ${GUI}/src/distroprofile.cpp ${GUI}/src/sleepadvice.cpp ${GUI}/src/coevidence.cpp ${GUI}/src/costrategy.cpp
    ${GUI}/src/consolelog.cpp)
target_include_directories(health-live PRIVATE ${GUI}/src)
target_link_libraries(health-live PRIVATE Qt6::Core)
target_compile_definitions(health-live PRIVATE QT_NO_KEYWORDS)
