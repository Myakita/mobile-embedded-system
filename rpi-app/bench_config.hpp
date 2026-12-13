#pragma once

// `edge --bench-config <config-v1.json>`: runs handle_config on every vector of the config message
// (protocol/vectors/config/config-v1.json), prints one PASS or FAIL line each, returns 0 when all pass.
int run_bench_config(const char* fixture_path);
