# Writes a header with the commit of the tree and whether the files the harness is built
# from have uncommitted changes. Recorded results and documents do not count, or every
# recorded run would make the next build look changed.
# The commit is "unknown" without git, and also when the tree is a plain folder inside
# another repository, whose commit would say nothing about it.
# It runs at every build and leaves the file alone when nothing changed.
# Usage: cmake -DSOURCE=<tree> -DHEADER=<file> -P revision.cmake
execute_process(COMMAND git -C ${SOURCE} rev-parse HEAD
  OUTPUT_VARIABLE revision OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET RESULT_VARIABLE failed)
execute_process(COMMAND git -C ${SOURCE} status --porcelain -- CMakeLists.txt cmake include tools
  OUTPUT_VARIABLE changes OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET RESULT_VARIABLE status_failed)
execute_process(COMMAND git -C ${SOURCE} rev-parse --show-prefix
  OUTPUT_VARIABLE prefix OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
if(failed OR status_failed OR NOT prefix STREQUAL "")
  set(revision "unknown")
  set(changes "unknown")
endif()
if(changes STREQUAL "")
  set(changed false)
else()
  set(changed true)
endif()
set(text "#define ROB_REVISION \"${revision}\"\n#define ROB_UNCOMMITTED_CHANGES ${changed}\n")
set(old "")
if(EXISTS ${HEADER})
  file(READ ${HEADER} old)
endif()
if(NOT old STREQUAL text)
  file(WRITE ${HEADER} "${text}")
endif()
