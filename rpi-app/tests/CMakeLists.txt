add_executable(test_telemetry test_telemetry.cpp)
target_link_libraries(test_telemetry PRIVATE edge_core)
add_test(NAME telemetry COMMAND test_telemetry)

add_executable(test_broker_config test_broker_config.cpp)
target_link_libraries(test_broker_config PRIVATE edge_core)
add_test(NAME broker_config COMMAND test_broker_config)

add_executable(test_lmash test_lmash.cpp)
target_link_libraries(test_lmash PRIVATE edge_core)
add_test(NAME lmash COMMAND test_lmash)

add_executable(test_telemetry_edge test_telemetry_edge.cpp)
target_link_libraries(test_telemetry_edge PRIVATE edge_core)
add_test(NAME telemetry_edge COMMAND test_telemetry_edge)

add_executable(test_broker_config_edge test_broker_config_edge.cpp)
target_link_libraries(test_broker_config_edge PRIVATE edge_core)
add_test(NAME broker_config_edge COMMAND test_broker_config_edge)

add_executable(test_lmash_edge test_lmash_edge.cpp)
target_link_libraries(test_lmash_edge PRIVATE edge_core)
target_compile_definitions(test_lmash_edge PRIVATE PROTOCOL_VECTORS_DIR="${PROJECT_SOURCE_DIR}/protocol/vectors")
add_test(NAME lmash_edge COMMAND test_lmash_edge)

add_executable(test_mqtt_edge test_mqtt_edge.cpp)
target_link_libraries(test_mqtt_edge PRIVATE edge_core)
add_test(NAME mqtt_edge COMMAND test_mqtt_edge)

add_executable(test_uart_framing test_uart_framing.cpp)
target_link_libraries(test_uart_framing PRIVATE edge_core PkgConfig::JSONC)
target_compile_definitions(test_uart_framing PRIVATE PROTOCOL_VECTORS_DIR="${PROJECT_SOURCE_DIR}/protocol/vectors")
add_test(NAME uart_framing COMMAND test_uart_framing)

add_executable(test_envelope test_envelope.cpp)
target_link_libraries(test_envelope PRIVATE edge_core PkgConfig::JSONC)
target_compile_definitions(test_envelope PRIVATE PROTOCOL_VECTORS_DIR="${PROJECT_SOURCE_DIR}/protocol/vectors")
add_test(NAME envelope COMMAND test_envelope)

add_executable(test_link test_link.cpp)
target_link_libraries(test_link PRIVATE edge_core PkgConfig::JSONC)
target_compile_definitions(test_link PRIVATE PROTOCOL_VECTORS_DIR="${PROJECT_SOURCE_DIR}/protocol/vectors")
add_test(NAME link COMMAND test_link)

add_executable(test_broker_config_keys test_broker_config_keys.cpp)
target_link_libraries(test_broker_config_keys PRIVATE edge_core)
add_test(NAME broker_config_keys COMMAND test_broker_config_keys)

add_executable(test_lmash_ack test_lmash_ack.cpp)
target_link_libraries(test_lmash_ack PRIVATE edge_core PkgConfig::JSONC)
target_compile_definitions(test_lmash_ack PRIVATE PROTOCOL_VECTORS_DIR="${PROJECT_SOURCE_DIR}/protocol/vectors")
add_test(NAME lmash_ack COMMAND test_lmash_ack)

add_executable(test_config_msg test_config_msg.cpp)
target_link_libraries(test_config_msg PRIVATE edge_core)
add_test(NAME config_msg COMMAND test_config_msg)
