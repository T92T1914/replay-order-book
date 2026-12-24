# Writes a header with the last commit that changed the files the harness is built from,
# and whether those files have uncommitted changes. Results and documents do not count, or
# every recorded run would make the next build look like another harness.
# The commit is "unknown" without git, and also when the tree is a plain folder inside
# another repository, whose commit would say nothing about it.
# It runs at every build and leaves the file alone when nothing changed.
# Usage: cmake -DSOURCE=<tree> -DHEADER=<file> -P revision.cmake
set(files CMakeLists.txt cmake include tools)
execute_process(COMMAND git -C ${SOURCE} log -1 --format=%H -- ${files}
  OUTPUT_VARIABLE revision OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET RESULT_VARIABLE failed)
execute_process(COMMAND git -C ${SOURCE} status --porcelain -- ${files}
  OUTPUT_VARIABLE changes OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET RESULT_VARIABLE status_failed)
execute_process(COMMAND git -C ${SOURCE} rev-parse --show-prefix
  OUTPUT_VARIABLE prefix OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
if(failed OR status_failed OR revision STREQUAL "" OR NOT prefix STREQUAL "")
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
