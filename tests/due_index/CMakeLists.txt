cmake_minimum_required(VERSION 3.20)
project(imtg_due_experiment LANGUAGES CXX)

# Standalone experiment, never a subdirectory of the normal build.
get_filename_component(root "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
set(BUILD_TESTING OFF)
set(IMTG_BUILD_MDBX ON)
add_subdirectory("${root}" imtg EXCLUDE_FROM_ALL)

# Instrument a private build-tree translation unit. Refuse a changed anchor
# rather than reporting zero counters or accidentally benchmarking stock code.
set(source "${root}/src/imtg/storage/mdbx_storage.cpp")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${source}")
file(READ "${source}" adapter)
function(instrument before after)
    string(FIND "${adapter}" "${before}" first)
    string(FIND "${adapter}" "${before}" last REVERSE)
    if(first EQUAL -1 OR NOT first EQUAL last)
        message(FATAL_ERROR "Recheck experiment instrumentation: ${before}")
    endif()
    string(REPLACE "${before}" "${after}" edited "${adapter}")
    set(adapter "${edited}" PARENT_SCOPE)
endfunction()

instrument("char*, 6> physical_names" "char*, 8> physical_names")
instrument([=["event_journal"};]=] [=["event_journal", "outbox_due", "render_intents_due"};]=])
instrument("final : public ITransaction {" [=[final : public ITransaction, public trial::Access {
    trial::View index(bool outbox) override {
        return {*m_owner.tables[outbox ? 6 : 7].rows, *m_native, m_scan_budget};
    }]=])
instrument("StorageScanPage page;" [=[if (trial::indexed) return trial::select(*this, name_space, continuation, limit);
        StorageScanPage page;]=])
instrument("if (status == mdbxc::ReadStatus::LimitExceeded) {"
    [=[trial::account(trial::stats.point, budget.usage());
            if (status == mdbxc::ReadStatus::LimitExceeded) {]=])
instrument("m_native.reset();" [=[trial::account(trial::stats.cursor, m_scan_budget.usage());
        m_native.reset();]=])
instrument("return revision.value();" [=[++trial::stats.writes;
        return revision.value();]=])
file(CONFIGURE OUTPUT instrumented.cpp CONTENT "#include \"trial.hpp\"\n${adapter}" @ONLY)

# Count actual repository decode sites (not IMR1 envelopes or validation of
# newly encoded values) and time the first successfully staged claim.
function(measure_core name)
    set(source "${root}/src/imtg/${name}.cpp")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${source}")
    file(READ "${source}" adapter)
    set(extra "")
    if(name STREQUAL "sessions/session")
        instrument("const auto separator = stored.value()->value.find"
            "++trial::stats.domain_decodes; const auto separator = stored.value()->value.find")
    elseif(name STREQUAL "sessions/render_intents")
        instrument("auto claim = decode_claim(id, side.value()->value);"
            "++trial::stats.domain_decodes; auto claim = decode_claim(id, side.value()->value);")
        instrument("decode_generation(std::string_view encoded)\n{"
            "decode_generation(std::string_view encoded)\n{\n    ++trial::stats.domain_decodes;")
        instrument("result.claims.push_back(" "trial::found(); result.claims.push_back(")
        set(extra "namespace trial { imtg::Result<imtg::StorageBytes> fixture_claim(const imtg::RenderIntentClaim& c) { return imtg::encode_claim(c); } }")
    elseif(name STREQUAL "reconciliation/outbox")
        instrument("const auto decoded = decode_outbox_effect(row.value()->value);"
            "++trial::stats.domain_decodes; const auto decoded = decode_outbox_effect(row.value()->value);")
        instrument("const auto decoded = decode_outbox_effect(entry.record.value);"
            "++trial::stats.domain_decodes; const auto decoded = decode_outbox_effect(entry.record.value);")
        instrument("page.effects.push_back(" "trial::found(); page.effects.push_back(")
    endif()
    get_filename_component(stem "${source}" NAME)
    set(generated "${CMAKE_CURRENT_BINARY_DIR}/${stem}")
    file(CONFIGURE OUTPUT "${generated}" CONTENT "#include \"trial.hpp\"\n${adapter}\n${extra}\n" @ONLY)
    get_target_property(sources imtg_core SOURCES)
    if(NOT "src/imtg/${name}.cpp" IN_LIST sources)
        message(FATAL_ERROR "Unexpected imtg_core sources for ${name}")
    endif()
    list(REMOVE_ITEM sources "src/imtg/${name}.cpp")
    set_property(TARGET imtg_core PROPERTY SOURCES "${sources};${generated}")
endfunction()
target_include_directories(imtg_core PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
target_compile_definitions(imtg_core PRIVATE NOMINMAX)
target_link_libraries(imtg_core PRIVATE $<BUILD_INTERFACE:mdbx_containers::mdbx_containers>)
measure_core(sessions/session)
measure_core(sessions/render_intents)
measure_core(reconciliation/outbox)
add_executable(due_experiment main.cpp instrumented.cpp)
target_compile_features(due_experiment PRIVATE cxx_std_17)
target_compile_definitions(due_experiment PRIVATE NOMINMAX)
target_include_directories(due_experiment PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}" "${root}/src/imtg/storage")
target_link_libraries(due_experiment PRIVATE imtg::core mdbx_containers::mdbx_containers)

# Independent first-access check: no imtg headers or instrumentation.
add_executable(range_probe EXCLUDE_FROM_ALL range_probe.cpp)
target_compile_features(range_probe PRIVATE cxx_std_17)
target_compile_definitions(range_probe PRIVATE NOMINMAX)
target_link_libraries(range_probe PRIVATE mdbx_containers::mdbx_containers)

enable_testing()
add_test(NAME due_restart COMMAND "${CMAKE_COMMAND}"
    "-DPROBE=$<TARGET_FILE:due_experiment>" -P "${CMAKE_CURRENT_SOURCE_DIR}/restart.cmake")
set_tests_properties(due_restart PROPERTIES TIMEOUT 60)
