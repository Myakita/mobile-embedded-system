# guard:deps:start -- ci/guard.py fails a PR that adds a dependency outside this block.
# libmosquitto is edge's MQTT client (Debian/Ubuntu: libmosquitto-dev; Yocto: mosquitto, built
# with PACKAGECONFIG ssl so TLS works).
find_package(PkgConfig REQUIRED)
pkg_check_modules(MOSQUITTO REQUIRED libmosquitto)
pkg_check_modules(JSONC REQUIRED IMPORTED_TARGET json-c)
find_package(OpenSSL REQUIRED COMPONENTS Crypto)
# guard:deps:end

add_library(edge_core telemetry.cpp broker_config.cpp config_msg.cpp envelope.cpp link.cpp lmash.cpp mqtt.cpp uart_framing.cpp ip_paths.cpp direct_framing.cpp direct_server.cpp broker_link.cpp)
target_include_directories(edge_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR} ${MOSQUITTO_INCLUDE_DIRS})
target_link_libraries(edge_core PUBLIC periph ${MOSQUITTO_LIBRARIES} OpenSSL::Crypto PkgConfig::JSONC)
target_link_directories(edge_core PUBLIC ${MOSQUITTO_LIBRARY_DIRS})
target_compile_options(edge_core PUBLIC ${MOSQUITTO_CFLAGS_OTHER})

add_executable(edge main.cpp bench_temperature.cpp bench_envelope.cpp bench_position.cpp bench_config.cpp)
target_link_libraries(edge PRIVATE edge_core PkgConfig::JSONC OpenSSL::Crypto)

set(BENCH_ENVELOPE_FIXTURE "${CMAKE_CURRENT_SOURCE_DIR}/../tests/crypto/bench-envelope.json")
if(EXISTS "${BENCH_ENVELOPE_FIXTURE}")
    add_test(NAME edge_bench_envelope COMMAND edge --bench-verify-aead "${BENCH_ENVELOPE_FIXTURE}")
endif()
add_test(NAME edge_envelope_vectors COMMAND edge --bench-verify-aead "${PROJECT_SOURCE_DIR}/protocol/vectors/envelope/aead-v1.json")
add_test(NAME edge_config_vectors COMMAND edge --bench-config "${PROJECT_SOURCE_DIR}/protocol/vectors/config/config-v1.json")

add_subdirectory(tests)
