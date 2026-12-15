# Programs built on the engine: the NASDAQ ITCH replay (DECISIONS.md 016) and
# the three-thread pipeline (DECISIONS.md 017). They include headers from
# feed/, bench/ and baseline/ by relative path.

add_executable(itch_synth itch_synth.cpp)
target_link_libraries(itch_synth PRIVATE ob ob_flags)

add_executable(itch_replay itch_replay.cpp)
target_link_libraries(itch_replay PRIVATE ob ob_flags)

find_package(Threads REQUIRED)
add_executable(ob_pipeline ob_pipeline.cpp)
target_link_libraries(ob_pipeline PRIVATE ob ob_flags Threads::Threads)

# End to end on a generated file, so the reader, the replay and the
# FastBook-against-std::map comparison on its command stream cannot bitrot.
# itch_replay exits 0 only if the whole file was read, the final book agrees
# with the feed and both books emitted the same events.
if(OB_BUILD_TESTS)
    add_test(NAME itch_synth_writes
             COMMAND itch_synth --out=${CMAKE_CURRENT_BINARY_DIR}/synth.itch
                     --orders=60000 --seed=11)
    add_test(NAME itch_replay_reads
             COMMAND itch_replay --symbol=OBSYN --repeat=1
                     ${CMAKE_CURRENT_BINARY_DIR}/synth.itch)
    set_tests_properties(itch_synth_writes PROPERTIES FIXTURES_SETUP itch_file)
    set_tests_properties(itch_replay_reads PROPERTIES FIXTURES_REQUIRED itch_file)
    # --yield because a CI runner has fewer free cores than the pipeline has
    # threads. Exits 0 only if one thread and three emit the same events.
    add_test(NAME pipeline_same_events
             COMMAND ob_pipeline --orders=40000 --repeat=1 --rate=0 --yield)
endif()
