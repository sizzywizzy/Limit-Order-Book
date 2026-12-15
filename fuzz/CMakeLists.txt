# Fuzz targets (cmake -DOB_FUZZ=ON).
#
#   fuzz_itch   the ITCH reader and the replay: arbitrary bytes as a file
#   fuzz_book   the three books against each other, and rebuild from the log
#
# Under Clang these are libFuzzer binaries with AddressSanitizer and
# UndefinedBehaviorSanitizer:   ./fuzz/fuzz_itch corpus_dir -max_total_time=60
# Under any other compiler they are linked with standalone_driver.cpp, which
# replays files and applies blind mutations:   ./fuzz/fuzz_itch --runs=100000 seed.itch

set(OB_FUZZ_TARGETS fuzz_itch fuzz_book)

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang" AND NOT OB_FUZZ_STANDALONE)
    foreach(target IN LISTS OB_FUZZ_TARGETS)
        add_executable(${target} ${target}.cpp)
        target_link_libraries(${target} PRIVATE ob ob_flags)
        target_compile_options(${target} PRIVATE
            -fsanitize=fuzzer,address,undefined -fno-omit-frame-pointer -g -O1)
        target_link_options(${target} PRIVATE -fsanitize=fuzzer,address,undefined)
    endforeach()
else()
    foreach(target IN LISTS OB_FUZZ_TARGETS)
        add_executable(${target} ${target}.cpp standalone_driver.cpp)
        target_link_libraries(${target} PRIVATE ob ob_flags)
    endforeach()
    # Short runs in CTest so the targets and the driver stay buildable and
    # the invariants they assert stay true. The seed is a generated ITCH day.
    if(OB_BUILD_TESTS AND OB_BUILD_TOOLS)
        add_test(NAME fuzz_seed_file
                 COMMAND itch_synth --out=${CMAKE_CURRENT_BINARY_DIR}/seed.itch
                         --orders=400 --seed=5 --symbol=FUZZ)
        set_tests_properties(fuzz_seed_file PROPERTIES FIXTURES_SETUP fuzz_seed)
        add_test(NAME fuzz_itch_smoke
                 COMMAND fuzz_itch --runs=20000 ${CMAKE_CURRENT_BINARY_DIR}/seed.itch)
        set_tests_properties(fuzz_itch_smoke PROPERTIES FIXTURES_REQUIRED fuzz_seed)
        add_test(NAME fuzz_book_smoke COMMAND fuzz_book --runs=20000)
    endif()
endif()
