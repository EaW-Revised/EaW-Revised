# Diagnostic heap profiler (legacy #3858). Built beside the viewer so the Windows cross build compiles it and keeps its
# PDB; written to the build tree, never to the viewer project, so no artifact or kit carries it.
add_library(eawr_heapprof SHARED heapprof.cpp)
add_executable(eawr_heaprun heaprun.cpp)
set_target_properties(eawr_heapprof eawr_heaprun PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "$<1:${CMAKE_CURRENT_BINARY_DIR}>"
    LIBRARY_OUTPUT_DIRECTORY "$<1:${CMAKE_CURRENT_BINARY_DIR}>")
target_link_libraries(eawr_heapprof PRIVATE psapi)
foreach(eawr_heap_target eawr_heapprof eawr_heaprun)
    target_compile_options(${eawr_heap_target} PRIVATE /W4 /WX /permissive- /EHsc)
    eawr_target_symbols(${eawr_heap_target})
endforeach()
