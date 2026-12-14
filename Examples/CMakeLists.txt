# Example programs built against the core library:
#   RingBuffExample - ring-buffer walkthrough with simulated frames (no camera)

function(hik_add_example name source)
    add_executable(${name} ${source})
    target_link_libraries(${name} PRIVATE hikcam_core)

    if(CMAKE_COMPILER_IS_GNUCXX OR CMAKE_CXX_COMPILER_ID MATCHES "Clang")
        target_compile_options(${name} PRIVATE -Wall -Wextra)
    endif()
endfunction()

hik_add_example(RingBuffExample RingBuffExample.cpp)
