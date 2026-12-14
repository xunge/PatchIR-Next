cmake_minimum_required(VERSION 3.20)
project(PatchIRNext VERSION 0.2.0 LANGUAGES C CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
find_package(LLVM REQUIRED CONFIG)
message(STATUS "LLVM ${LLVM_PACKAGE_VERSION}")

add_library(patchir_core STATIC
  src/Matching/Graph.cpp
  src/Matching/CFG.cpp
  src/Matching/ICmp.cpp
  src/Matching/BlockRefine.cpp
  src/Matching/Semantic.cpp
  src/Matching/Instructions.cpp
  src/Matching/Refine.cpp
  src/Matching/Memory.cpp
  src/Matching/Flow.cpp
  src/Analysis/SSA.cpp
  src/Analysis/PHI.cpp
  src/Diff/Globals.cpp
  src/Diff/View.cpp
  src/Diff/Generate.cpp)
target_include_directories(patchir_core PUBLIC include)
target_include_directories(patchir_core SYSTEM PUBLIC ${LLVM_INCLUDE_DIRS})
target_compile_options(patchir_core PRIVATE -Wall -Wextra)
target_link_libraries(patchir_core PUBLIC LLVM)

add_executable(patchir src/CLI/main.cpp)
target_compile_options(patchir PRIVATE -Wall -Wextra)
target_link_libraries(patchir PRIVATE patchir_core)

include(CTest)
if(BUILD_TESTING)
  find_package(Python3 REQUIRED COMPONENTS Interpreter)
  find_file(LIT_SCRIPT lit.py HINTS "${LLVM_TOOLS_BINARY_DIR}/../build/utils/lit" REQUIRED)
  add_test(NAME patchir-presentation COMMAND ${Python3_EXECUTABLE}
    ${CMAKE_SOURCE_DIR}/tests/unit/presentation.py $<TARGET_FILE:patchir>)
  add_executable(semantic-test tests/unit/semantic.cpp)
  target_link_libraries(semantic-test PRIVATE patchir_core)
  add_test(NAME patchir-semantic COMMAND semantic-test)
  add_executable(cfg-test tests/unit/cfg.cpp)
  target_link_libraries(cfg-test PRIVATE patchir_core)
  add_test(NAME patchir-cfg COMMAND cfg-test)
  add_executable(refinement-test tests/unit/refinement.cpp)
  target_link_libraries(refinement-test PRIVATE patchir_core)
  add_test(NAME patchir-refinement COMMAND refinement-test)
  add_executable(paired-test tests/unit/paired.cpp)
  target_link_libraries(paired-test PRIVATE patchir_core)
  add_test(NAME patchir-lit COMMAND ${Python3_EXECUTABLE} ${LIT_SCRIPT}
    -sv -Dbuild=${CMAKE_BINARY_DIR} ${CMAKE_SOURCE_DIR}/tests)
  set_tests_properties(patchir-lit PROPERTIES
    ENVIRONMENT "PYTHONDONTWRITEBYTECODE=1;TMPDIR=${CMAKE_BINARY_DIR}")
endif()
