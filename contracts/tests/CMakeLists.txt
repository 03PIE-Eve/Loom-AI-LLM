cmake_minimum_required(VERSION 3.21)
project(LoomAiContractsConsumerTests LANGUAGES CXX)

# This project consumes a package installation. It is independent of the
# Contracts source build and can compile the earlier probes against 1.28 and 1.29 too.
set(LOOM_AI_CONTRACTS_TEST_VERSION "1.30.0" CACHE STRING "Exact installed Contracts version to consume")
find_package(LoomAiContracts ${LOOM_AI_CONTRACTS_TEST_VERSION} EXACT CONFIG REQUIRED)
enable_testing()

function(add_contract_consumer target source)
    add_executable(${target} ${source})
    set_target_properties(${target} PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED YES CXX_EXTENSIONS NO)
    target_link_libraries(${target} PRIVATE LoomAi::Contracts)
    if(MSVC)
        target_compile_options(${target} PRIVATE /utf-8 /permissive-)
    endif()
endfunction()

add_contract_consumer(legacy_ports_consumer legacy_ports_consumer.cpp)
add_test(NAME contracts.legacy_ports COMMAND legacy_ports_consumer)

if(LOOM_AI_CONTRACTS_TEST_VERSION VERSION_GREATER_EQUAL "1.29")
    add_contract_consumer(team_text_consumer team_text_consumer.cpp)
    foreach(case IN ITEMS scope wire results fake_owner)
        add_test(NAME contracts.team_text_${case} COMMAND team_text_consumer ${case})
    endforeach()
endif()

if(LOOM_AI_CONTRACTS_TEST_VERSION VERSION_GREATER_EQUAL "1.30")
    add_contract_consumer(team_text_board_consumer team_text_board_consumer.cpp)
    foreach(case IN ITEMS scope metadata read_only)
        add_test(NAME contracts.team_text_board_${case} COMMAND team_text_board_consumer ${case})
    endforeach()
endif()
