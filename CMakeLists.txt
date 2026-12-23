cmake_minimum_required(VERSION 3.22)

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(esp32_gogo VERSION 0.1.0)

# ESP-IDF 6.0.2 can return a null lwIP thread semaphore on allocation failure.
idf_component_get_property(gogo_lwip lwip COMPONENT_LIB)
target_compile_options(${gogo_lwip} PRIVATE -include
    "${CMAKE_CURRENT_SOURCE_DIR}/components/network/lwip_sem_guard.h")
