
file (GLOB_RECURSE deluge_dsp_SOURCES
  CONFIGURE_DEPENDS
  ${CMAKE_CURRENT_LIST_DIR}/*.c
  ${CMAKE_CURRENT_LIST_DIR}/*.cpp
  ${CMAKE_CURRENT_LIST_DIR}/*.s
)

add_library(deluge_dsp STATIC ${deluge_dsp_SOURCES})

target_include_directories(deluge_dsp PRIVATE
  ${CMAKE_CURRENT_LIST_DIR}/..
  ${SHARED_INCLUDE}
)

target_include_directories(deluge_dsp PUBLIC
  ${CMAKE_CURRENT_BINARY_DIR}
)

set_target_properties(deluge_dsp
    PROPERTIES
        C_STANDARD ${DELUGE_C_STANDARD}
        C_STANDARD_REQUIRED ON
        CXX_STANDARD ${DELUGE_CXX_STANDARD}
        CXX_STANDARD_REQUIRED ON
        CXX_EXTENSIONS ON
        UNITY_BUILD true
)

target_link_libraries(deluge_dsp PRIVATE
    NE10
    eyalroz_printf
    argon
)

target_compile_definitions(deluge_dsp PUBLIC
        $<$<CONFIG:DEBUG,RELWITHDEBINFO>:IN_HARDWARE_DEBUG=1>
        $<$<CONFIG:DEBUG,RELWITHDEBINFO>:ENABLE_TEXT_OUTPUT=1>
)

target_compile_options(deluge_dsp PRIVATE
    ${DELUGE_COMMON_COMPILE_OPTIONS}
    # use a unity build instead (combine all cpp to one before compiling), which has similar gains without the arm/thumb issues
    "-fno-lto"
    # we're not using lto so go ahead and inline
    "-finline-functions"
    # Build dsp code with arm mode
    "-marm"
)

# stmlib (vendored, MIT). Shared support code for both Mutable ports below --
# see stmlib/CMakeLists.txt for why it is one target, not two.
add_subdirectory(stmlib)

# Mutable Instruments Plaits (vendored, MIT). Separate target -- see
# plaits/CMakeLists.txt for why it is not folded into this unity build.
add_subdirectory(plaits)
target_link_libraries(deluge_dsp PUBLIC plaits_dsp)

# Mutable Instruments Clouds / Parasites (vendored, MIT). Separate target --
# see clouds/CMakeLists.txt for why it is not folded into this unity build.
# clouds_adapter.cpp, compiled as part of deluge_dsp itself, is what actually
# calls into clouds_dsp.
add_subdirectory(clouds)
target_link_libraries(deluge_dsp PUBLIC clouds_dsp)

# Keep clouds_adapter.cpp out of the unity build. clouds_dsp is a separate
# target precisely so upstream translation units are never concatenated with
# ours, but the adapter lives in deluge_dsp and includes upstream headers, so
# without this the macros stmlib.h defines -- NULL, CLIP, CONSTRAIN, UNROLL2/4/8,
# IN_RAM -- get textually merged into whatever Deluge sources share its chunk.
# That is not hypothetical: it is how a missing #include in dsp/dx/aligned_buf.h
# stayed hidden until this file grew and reshuffled the chunk.
set_source_files_properties(
    ${CMAKE_CURRENT_LIST_DIR}/clouds_adapter.cpp
    PROPERTIES SKIP_UNITY_BUILD_INCLUSION ON
)

# Elixir Drums (dsp/elixir: the Erica Synths LXR-02 voice port, GPL-3.0-only -- see its
# NOTICE-LXR.md). Kept out of the unity build for the same reason as clouds_adapter.cpp: adding
# translation units reshuffles every chunk after them, and the chunks as they stand hide a macro
# clash between plaits' fx_engine.h and reverb/fx_engine.hpp. Built on their own, these files
# change nothing about how the rest of deluge_dsp is concatenated.
file(GLOB elixir_SOURCES CONFIGURE_DEPENDS ${CMAKE_CURRENT_LIST_DIR}/elixir/*.cpp)
set_source_files_properties(
    ${elixir_SOURCES}
    ${CMAKE_CURRENT_LIST_DIR}/elixir_adapter.cpp
    PROPERTIES SKIP_UNITY_BUILD_INCLUSION ON
)
