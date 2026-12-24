# SPDX-License-Identifier: GPL-2.0-only
if(NOT WIN32 OR NOT AX_WINAWDL_SOURCE OR NOT AX_OWL_SOURCE)
  message(FATAL_ERROR "The offline client requires Windows and both pinned source trees")
endif()
enable_language(C)
find_package(Python3 3.10 REQUIRED COMPONENTS Interpreter)
set(harness "${CMAKE_CURRENT_LIST_DIR}")
set(generated "${CMAKE_CURRENT_BINARY_DIR}/private-client")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
  "${harness}/prepare.py" "${CMAKE_CURRENT_SOURCE_DIR}/../../../scripts/patch-awdl.py"
  "${AX_WINAWDL_SOURCE}/awdl/win/radio_client.c" "${AX_WINAWDL_SOURCE}/awdl/win/radio_client.h"
  "${AX_WINAWDL_SOURCE}/awdl/win/frame_fixup.c" "${AX_WINAWDL_SOURCE}/awdl/win/frame_fixup.h"
  "${AX_WINAWDL_SOURCE}/radio/radio_link.h")
execute_process(COMMAND "${Python3_EXECUTABLE}" -I "${harness}/prepare.py"
  "${AX_WINAWDL_SOURCE}" "${AX_OWL_SOURCE}" "${generated}" COMMAND_ERROR_IS_FATAL ANY)

# Keep GPL-3.0-or-later winawdl code in its own executable.
add_executable(ax_private_client "${harness}/client.c" "${generated}/radio_client.c"
               "${generated}/frame_fixup.c")
target_include_directories(ax_private_client PRIVATE "${generated}" "${harness}")
set_target_properties(ax_private_client PROPERTIES C_STANDARD 17 C_STANDARD_REQUIRED YES)
target_compile_definitions(rtl8852a_bringup_selftest PRIVATE AX_PRIVATE_CLIENT)
foreach(mode exchange queue_limit version truncated oversized replacement)
  add_test(NAME ax.awdld.${mode} COMMAND "${Python3_EXECUTABLE}" -I "${harness}/run.py"
           "$<TARGET_FILE:rtl8852a_bringup_selftest>" "$<TARGET_FILE:ax_private_client>" ${mode})
  set_tests_properties(ax.awdld.${mode} PROPERTIES TIMEOUT 25)
endforeach()
