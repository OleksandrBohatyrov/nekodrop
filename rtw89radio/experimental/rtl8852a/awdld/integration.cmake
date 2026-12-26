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
if(AX_RADIOTAP_SOURCE)
  file(GLOB_RECURSE inputs CONFIGURE_DEPENDS "${AX_WINAWDL_SOURCE}/awdl/compat/*"
       "${AX_OWL_SOURCE}/src/*" "${AX_RADIOTAP_SOURCE}/*.c" "${AX_RADIOTAP_SOURCE}/*.h")
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${inputs})
endif()
execute_process(COMMAND "${Python3_EXECUTABLE}" -I "${harness}/prepare.py"
  "${AX_WINAWDL_SOURCE}" "${AX_OWL_SOURCE}" "${generated}" ${AX_RADIOTAP_SOURCE} COMMAND_ERROR_IS_FATAL ANY)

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

if(AX_RADIOTAP_SOURCE)
  # OWL uses GNU C and packed bitfields, including when the AX backend uses MSVC.
  if(MSVC)
    find_program(AX_OWL_CC NAMES gcc HINTS "C:/mingw64/bin" "C:/msys64/mingw64/bin"
                 "C:/msys64/ucrt64/bin" REQUIRED)
  else()
    set(AX_OWL_CC "${CMAKE_C_COMPILER}")
    set(owl_flags "${CMAKE_C_FLAGS}")
  endif()
  set(owl_build "${CMAKE_CURRENT_BINARY_DIR}/owl-build")
  add_custom_target(ax_owl ALL
    COMMAND "${CMAKE_COMMAND}" -G Ninja -S "${harness}/owl" -B "${owl_build}"
      "-DCMAKE_C_COMPILER=${AX_OWL_CC}" "-DCMAKE_C_FLAGS=${owl_flags}"
      "-DCMAKE_BUILD_TYPE=$<CONFIG>" "-DSOURCE=${generated}"
    COMMAND "${CMAKE_COMMAND}" --build "${owl_build}" --parallel 4
    VERBATIM)
  foreach(mode discovery election weak self invalid incomplete)
    add_test(NAME ax.owl.${mode} COMMAND "${Python3_EXECUTABLE}" -I "${harness}/run.py"
      "$<TARGET_FILE:rtl8852a_bringup_selftest>" "${owl_build}/owl_client.exe" owl_${mode})
    set_tests_properties(ax.owl.${mode} PROPERTIES TIMEOUT 35)
  endforeach()
  add_test(NAME ax.owl.relay COMMAND "${Python3_EXECUTABLE}" -I "${harness}/run.py"
    "$<TARGET_FILE:rtl8852a_bringup_selftest>" "${owl_build}/owl_client.exe" probe)
  set_tests_properties(ax.owl.relay PROPERTIES TIMEOUT 40)
  add_test(NAME ax.owl.ip COMMAND "${Python3_EXECUTABLE}" -I "${harness}/run.py"
    "$<TARGET_FILE:rtl8852a_bringup_selftest>" "${owl_build}/owl_client.exe" ip_probe)
  set_tests_properties(ax.owl.ip PROPERTIES TIMEOUT 40)
  foreach(fault stop loss)
    add_test(NAME ax.owl.duplex.${fault} COMMAND "${Python3_EXECUTABLE}" -I "${harness}/run.py"
      "$<TARGET_FILE:rtl8852a_bringup_selftest>" "${owl_build}/owl_client.exe" ip_probe_${fault})
    set_tests_properties(ax.owl.duplex.${fault} PROPERTIES TIMEOUT 40)
  endforeach()
  add_test(NAME ax.owl.mesh COMMAND "${Python3_EXECUTABLE}" -I "${harness}/run.py"
    "$<TARGET_FILE:rtl8852a_bringup_selftest>" "${owl_build}/owl_client.exe" mesh_probe)
  set_tests_properties(ax.owl.mesh PROPERTIES TIMEOUT 40)
  foreach(mode clean reorder duplicate loss corrupt exhausted)
    add_test(NAME ax.owl.file.${mode} COMMAND "${Python3_EXECUTABLE}" -I "${harness}/run.py"
      "$<TARGET_FILE:rtl8852a_bringup_selftest>" "${owl_build}/owl_client.exe" pair_${mode})
    set_tests_properties(ax.owl.file.${mode} PROPERTIES TIMEOUT 35)
  endforeach()
endif()
