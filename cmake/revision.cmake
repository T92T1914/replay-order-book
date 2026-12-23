# Writes a header with the commit of the tree and whether it has uncommitted changes.
# It runs at every build and leaves the file alone when nothing changed.
# Usage: cmake -DSOURCE=<tree> -DHEADER=<file> -P revision.cmake
execute_process(COMMAND git -C ${SOURCE} rev-parse HEAD
  OUTPUT_VARIABLE revision OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET RESULT_VARIABLE failed)
execute_process(COMMAND git -C ${SOURCE} status --porcelain
  OUTPUT_VARIABLE changes OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET RESULT_VARIABLE status_failed)
if(failed OR status_failed)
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
