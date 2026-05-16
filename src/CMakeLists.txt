add_library(lpipe_core STATIC
    shm.cpp
    endpoint.cpp
)
target_include_directories(lpipe_core PUBLIC
    ${CMAKE_SOURCE_DIR}/include
)

# Conditionally link librt — only needed on older glibc (<2.17)
include(CheckLibraryExists)
check_library_exists(rt shm_open "" HAVE_RT)
if(HAVE_RT)
    target_link_libraries(lpipe_core PUBLIC rt)
endif()
