cmake_minimum_required(VERSION 3.20)
project(replay_order_book LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

set(ROB_SANITIZER "" CACHE STRING "Sanitizer for every target: thread, address or empty")
if(ROB_SANITIZER STREQUAL "thread")
  add_compile_options(-fsanitize=thread -O1 -g)
  add_link_options(-fsanitize=thread)
elseif(ROB_SANITIZER STREQUAL "address")
  add_compile_options(-fsanitize=address,undefined -fno-sanitize-recover=all -O1 -g)
  add_link_options(-fsanitize=address,undefined)
elseif(NOT ROB_SANITIZER STREQUAL "")
  message(FATAL_ERROR "ROB_SANITIZER is '${ROB_SANITIZER}' and must be thread, address or empty")
endif()

function(rob_warnings target)
  if(MSVC)
    target_compile_options(${target} PRIVATE /W4 /WX)
  else()
    target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic -Werror)
  endif()
endfunction()

find_package(Threads REQUIRED)

add_library(rob_itch INTERFACE)
target_include_directories(rob_itch INTERFACE include)

include(CTest)
if(BUILD_TESTING)
  add_executable(itch_parser_test tests/itch_parser_test.cpp)
  target_link_libraries(itch_parser_test PRIVATE rob_itch)
  rob_warnings(itch_parser_test)
  add_test(NAME itch_parser COMMAND itch_parser_test)

  add_executable(moldudp64_test tests/moldudp64_test.cpp)
  target_link_libraries(moldudp64_test PRIVATE rob_itch)
  rob_warnings(moldudp64_test)
  add_test(NAME moldudp64 COMMAND moldudp64_test)

  add_library(rob_books INTERFACE)
  target_link_libraries(rob_books INTERFACE rob_itch)
  add_executable(book_test tests/book_test.cpp)
  target_link_libraries(book_test PRIVATE rob_books)
  rob_warnings(book_test)
  add_test(NAME books COMMAND book_test)

  # The seeded faults and the replay through UDP on 127.0.0.1.
  function(rob_packet_test target)
    add_executable(${target} tests/packet_replay_test.cpp)
    target_link_libraries(${target} PRIVATE Threads::Threads)
    rob_warnings(${target})
    if(WIN32)
      target_link_libraries(${target} PRIVATE ws2_32)
    endif()
  endfunction()
  rob_packet_test(packet_replay_test)
  target_link_libraries(packet_replay_test PRIVATE rob_books)
  add_test(NAME packet_replay COMMAND packet_replay_test)
  set_tests_properties(packet_replay PROPERTIES TIMEOUT 900)

  # Each planted build breaks one line of the recovery in a copy of the receiver. Its
  # test passes only when a seeded replay ends unlike the clean replay.
  set(receiver_header ${CMAKE_CURRENT_SOURCE_DIR}/include/rob/mold_receiver.hpp)
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${receiver_header})
  file(READ ${receiver_header} receiver_source)
  function(rob_planted_recovery name original planted)
    string(REPLACE "${original}" "${planted}" planted_source "${receiver_source}")
    if(planted_source STREQUAL receiver_source)
      message(FATAL_ERROR "mold_receiver.hpp no longer holds '${original}'")
    endif()
    set(planted_dir ${CMAKE_CURRENT_BINARY_DIR}/planted/${name})
    file(WRITE ${planted_dir}/rob/mold_receiver.hpp "${planted_source}")
    rob_packet_test(planted_${name})
    target_include_directories(planted_${name} PRIVATE ${planted_dir})
    target_link_libraries(planted_${name} PRIVATE rob_books)
    add_test(NAME planted_${name} COMMAND planted_${name} seeds)
    set_tests_properties(planted_${name} PROPERTIES
      TIMEOUT 900
      PASS_REGULAR_EXPRESSION "the book differs from the clean replay: yes")
  endfunction()
  # An overlapping packet is applied from its start.
  rob_planted_recovery(overlap_skip "skip = expected_ - packet.header.sequence" "skip = 0")
  # The session ends at the first end of session packet, whatever is still missing.
  rob_planted_recovery(early_end "end_ && expected_ >= *end_ && !missing()" "end_.has_value()")

  add_executable(spsc_queue_test tests/spsc_queue_test.cpp)
  target_link_libraries(spsc_queue_test PRIVATE rob_itch)
  rob_warnings(spsc_queue_test)
  add_test(NAME spsc_queue COMMAND spsc_queue_test)

  # The large ring is the ordinary case. The ring of two is often full or empty,
  # so both sides keep reading the other side's index. A queue that loses an element
  # leaves the consumer waiting, and the time limit ends that.
  add_executable(spsc_stress tests/spsc_stress.cpp)
  target_link_libraries(spsc_stress PRIVATE rob_itch Threads::Threads)
  rob_warnings(spsc_stress)
  add_test(NAME spsc_stress_1024 COMMAND spsc_stress 10000000 1024)
  add_test(NAME spsc_stress_2 COMMAND spsc_stress 1000000 2)
  set_tests_properties(spsc_stress_1024 spsc_stress_2 PROPERTIES PROCESSORS 2 TIMEOUT 600)

  # Each planted build weakens one acquire or release in a copy of the queue to
  # relaxed. The test passes only when ThreadSanitizer reports the race this opens,
  # so the job shows that every one of the four orders is needed and is checked.
  if(ROB_SANITIZER STREQUAL "thread")
    set(queue_header ${CMAKE_CURRENT_SOURCE_DIR}/include/rob/spsc_queue.hpp)
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${queue_header})
    file(READ ${queue_header} queue_source)
    function(rob_planted_order name operation)
      string(REGEX REPLACE "memory_order_(acquire|release)" "memory_order_relaxed" weakened "${operation}")
      string(REPLACE "${operation}" "${weakened}" planted_source "${queue_source}")
      if(planted_source STREQUAL queue_source)
        message(FATAL_ERROR "spsc_queue.hpp no longer holds '${operation}'")
      endif()
      set(planted_dir ${CMAKE_CURRENT_BINARY_DIR}/planted/${name})
      file(WRITE ${planted_dir}/rob/spsc_queue.hpp "${planted_source}")
      add_executable(planted_${name} tests/spsc_stress.cpp)
      target_include_directories(planted_${name} PRIVATE ${planted_dir})
      target_link_libraries(planted_${name} PRIVATE Threads::Threads)
      rob_warnings(planted_${name})
      add_test(NAME planted_${name} COMMAND planted_${name} 100000 4)
      set_tests_properties(planted_${name} PROPERTIES
        PROCESSORS 2
        TIMEOUT 120
        ENVIRONMENT "TSAN_OPTIONS=halt_on_error=1"
        PASS_REGULAR_EXPRESSION "WARNING: ThreadSanitizer: data race")
    endfunction()
    rob_planted_order(tail_store "producer_.tail.store(tail + 1, std::memory_order_release)")
    rob_planted_order(tail_load "producer_.tail.load(std::memory_order_acquire)")
    rob_planted_order(head_store "consumer_.head.store(head + 1, std::memory_order_release)")
    rob_planted_order(head_load "consumer_.head.load(std::memory_order_acquire)")
  endif()
endif()

add_executable(replay_compare tools/replay_compare.cpp)
target_link_libraries(replay_compare PRIVATE rob_itch Threads::Threads)
rob_warnings(replay_compare)

add_executable(packet_recovery tools/packet_recovery.cpp)
target_link_libraries(packet_recovery PRIVATE rob_itch Threads::Threads)
rob_warnings(packet_recovery)

# The harness writes the commit and the flags it was built from into the record of
# every run. The commit is read at every build.
add_custom_target(rob_revision
  COMMAND ${CMAKE_COMMAND} -DSOURCE=${CMAKE_CURRENT_SOURCE_DIR}
    -DHEADER=${CMAKE_CURRENT_BINARY_DIR}/revision/rob_revision.hpp
    -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/revision.cmake
  BYPRODUCTS ${CMAKE_CURRENT_BINARY_DIR}/revision/rob_revision.hpp
  VERBATIM)
add_executable(latency tools/latency.cpp)
target_link_libraries(latency PRIVATE rob_itch Threads::Threads)
rob_warnings(latency)
add_dependencies(latency rob_revision)
target_include_directories(latency PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/revision)
target_compile_definitions(latency PRIVATE
  "ROB_BUILD_TYPE=\"$<CONFIG>\""
  "ROB_BUILD_FLAGS=\"${CMAKE_CXX_FLAGS} $<$<CONFIG:Debug>:${CMAKE_CXX_FLAGS_DEBUG}>$<$<CONFIG:Release>:${CMAKE_CXX_FLAGS_RELEASE}>$<$<CONFIG:RelWithDebInfo>:${CMAKE_CXX_FLAGS_RELWITHDEBINFO}>$<$<CONFIG:MinSizeRel>:${CMAKE_CXX_FLAGS_MINSIZEREL}> $<JOIN:$<TARGET_PROPERTY:latency,COMPILE_OPTIONS>, > C++20\"")

find_package(Python3 COMPONENTS Interpreter)
if(BUILD_TESTING AND Python3_FOUND)
  add_test(NAME fetch_itch COMMAND ${Python3_EXECUTABLE} -I ${CMAKE_SOURCE_DIR}/scripts/test_fetch_itch.py)
  add_test(NAME check_results COMMAND ${Python3_EXECUTABLE} -I ${CMAKE_SOURCE_DIR}/scripts/test_check_results.py)
  add_test(NAME draw_figure COMMAND ${Python3_EXECUTABLE} -I ${CMAKE_SOURCE_DIR}/scripts/test_draw_figure.py)
endif()

# The command line tools run on a synthetic slice, because no Nasdaq data is stored here.
if(BUILD_TESTING)
  add_executable(replay_test tests/replay_test.cpp)
  target_link_libraries(replay_test PRIVATE rob_itch Threads::Threads)
  rob_warnings(replay_test)
  add_test(NAME replay COMMAND replay_test)

  add_executable(write_synthetic_slice tests/write_synthetic_slice.cpp)
  rob_warnings(write_synthetic_slice)
  set(synthetic_slice ${CMAKE_CURRENT_BINARY_DIR}/synthetic.itch)
  add_test(NAME write_synthetic_slice COMMAND write_synthetic_slice ${synthetic_slice} 20000)
  add_test(NAME replay_compare COMMAND replay_compare ${synthetic_slice} 7)
  set_tests_properties(write_synthetic_slice PROPERTIES FIXTURES_SETUP synthetic_slice)
  set_tests_properties(replay_compare PROPERTIES FIXTURES_REQUIRED synthetic_slice)

  # A run that compares nothing must fail. The slice holds stock 7, so 9 names no
  # stock in it and 65543 would wrap to 7 if it were cut to 16 bits. Each case also
  # requires the message of its own refusal.
  set(no_book "no message changed the book")
  set(no_number "locate must be a whole number")
  function(rob_refuses program name locate expect)
    add_test(NAME ${program}_${name} COMMAND ${CMAKE_COMMAND} -DEXPECT=${expect}
      -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/refuses.cmake --
      $<TARGET_FILE:${program}> ${synthetic_slice} ${locate})
    set_tests_properties(${program}_${name} PROPERTIES
      FIXTURES_REQUIRED synthetic_slice PROCESSORS 2 TIMEOUT 600)
  endfunction()
  foreach(program replay_compare packet_recovery)
    rob_refuses(${program} other_stock 9 "${no_book}")
    rob_refuses(${program} not_a_number abc "${no_number}")
    rob_refuses(${program} trailing_text 7x "${no_number}")
    rob_refuses(${program} out_of_range 65543 "${no_number}")
  endforeach()
  set_tests_properties(replay replay_compare PROPERTIES PROCESSORS 2 TIMEOUT 600)
  add_test(NAME packet_recovery COMMAND packet_recovery ${synthetic_slice} 7)
  set_tests_properties(packet_recovery PROPERTIES FIXTURES_REQUIRED synthetic_slice TIMEOUT 600)
  # Every option but the locate is valid, so the locate is the only reason to refuse.
  add_test(NAME latency_out_of_range COMMAND ${CMAKE_COMMAND} "-DEXPECT=${no_number}"
    -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/refuses.cmake --
    $<TARGET_FILE:latency> --slice ${synthetic_slice} --locate 65543
    --mode saturated --clock os --handler-cpu 0 --book-cpu 1
    --samples ${CMAKE_CURRENT_BINARY_DIR}/refused.bin --json ${CMAKE_CURRENT_BINARY_DIR}/refused.json)
  set_tests_properties(latency_out_of_range PROPERTIES
    FIXTURES_REQUIRED synthetic_slice PROCESSORS 2 TIMEOUT 600)
  if(Python3_FOUND)
    add_test(NAME latency COMMAND ${Python3_EXECUTABLE} -I ${CMAKE_SOURCE_DIR}/scripts/test_run_latency.py
      $<TARGET_FILE:latency> ${synthetic_slice})
    set_tests_properties(latency PROPERTIES FIXTURES_REQUIRED synthetic_slice PROCESSORS 2 TIMEOUT 600)
  endif()
endif()
