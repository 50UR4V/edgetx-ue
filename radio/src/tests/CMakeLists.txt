
add_library(gtests-radio-lib STATIC EXCLUDE_FROM_ALL
  ${googletest_SOURCE_DIR}/googletest/src/gtest-all.cc
)
target_include_directories(gtests-radio-lib PRIVATE
  ${googletest_SOURCE_DIR}/googletest
)

set(TESTS_PATH ${RADIO_SRC_DIR}/tests)
set(TESTS_BUILD_PATH ${CMAKE_CURRENT_BINARY_DIR})
configure_file(${RADIO_SRC_DIR}/tests/location.h.in ${CMAKE_CURRENT_BINARY_DIR}/location.h @ONLY)
include_directories(${CMAKE_CURRENT_BINARY_DIR})

# AppleClang >=17 ASan hangs at startup on recent macOS (e.g. "Tahoe").
set(TESTS_ASAN_DEFAULT ON)
if(APPLE AND CMAKE_CXX_COMPILER_ID STREQUAL "AppleClang" AND
   CMAKE_CXX_COMPILER_VERSION VERSION_GREATER_EQUAL 17.0)
  message(WARNING "Disabling ASan for gtests-radio: AppleClang "
    "${CMAKE_CXX_COMPILER_VERSION} is known to hang at startup on this "
    "platform. Pass -DTESTS_ASAN=ON to force it back on, e.g. with a "
    "non-Apple clang.")
  set(TESTS_ASAN_DEFAULT OFF)
endif()
option(TESTS_ASAN "Enable AddressSanitizer for gtests-radio" ${TESTS_ASAN_DEFAULT})

set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS_DEBUG} -O0")
set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS_DEBUG} -O0 ${WARNING_FLAGS}")
if(TESTS_ASAN)
  set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} -fsanitize=address")
  set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -fsanitize=address")
endif()

file(GLOB TEST_SRC_FILES ${RADIO_SRC_DIR}/tests/*.cpp
  CONFIGURE_DEPENDS "${RADIO_SRC_DIR}/tests/*.cpp")

set(TEST_SRC_FILES ${TEST_SRC_FILES}
  ${SIMU_SRC}
)

add_executable(gtests-radio EXCLUDE_FROM_ALL
  ${TEST_SRC_FILES}
)
target_compile_options(gtests-radio PRIVATE ${SIMU_SRC_OPTIONS})

target_link_libraries(gtests-radio gtests-radio-lib)
if(USB_COMPANION)   # UltraEdge: the overlay's codec (the firmware links it as ultraedge_protocol), for ue3x_companion.cpp
  target_sources(gtests-radio PRIVATE ${RADIO_SRC_DIR}/thirdparty/ultraedge/protocol.cpp)
endif()
message(STATUS "Added optional gtests target")

# End-to-end runtime tests: the whole firmware booted in the simulator library,
# one scenario per process (see tests/e2e/e2e_main.cpp).
file(GLOB E2E_SRC_FILES ${RADIO_SRC_DIR}/tests/e2e/*.cpp
  CONFIGURE_DEPENDS "${RADIO_SRC_DIR}/tests/e2e/*.cpp")
add_executable(e2e-radio EXCLUDE_FROM_ALL ${E2E_SRC_FILES} ${SIMU_SRC})
target_compile_options(e2e-radio PRIVATE ${SIMU_SRC_OPTIONS})
target_include_directories(e2e-radio PRIVATE ${RADIO_SRC_DIR}/targets/simu)
if(USB_COMPANION)   # UltraEdge: the overlay's codec, as for gtests-radio (scenarios_uelink.cpp, R1/R2)
  target_sources(e2e-radio PRIVATE ${RADIO_SRC_DIR}/thirdparty/ultraedge/protocol.cpp)
endif()
# Leave out what nothing reaches, as the firmware link does: a GUI=NO build
# still compiles helper files with functions that only a GUI would call.
if(APPLE)
  target_link_options(e2e-radio PRIVATE -Wl,-dead_strip)
else()
  target_link_options(e2e-radio PRIVATE -Wl,--gc-sections)
endif()
