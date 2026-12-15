#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

namespace km3::server {

struct DatabaseConfig {
    std::string host = "/var/run/postgresql";
    std::uint16_t port = 5432;
    std::string user = "km3";
    std::string dbname = "km3";
    std::string password_env = "KM3_DB_PASSWORD";
    std::size_t max_connections = 8;
    int connect_timeout_seconds = 3;
    int acquire_timeout_ms = 2000;
    int statement_timeout_ms = 3000;
    // Explicit test isolation only; empty means deployment role's default schema.
    std::string schema;
};

struct Config {
    std::string listen = "127.0.0.1";
    std::uint16_t port = 8080;
    std::string api_prefix = "/api/v1";
    std::string environment = "test";
    DatabaseConfig database;
    std::string data_root = "/var/lib/km3-server";
    std::string migrations_path = "server/migrations";
    std::size_t max_command_queue = 1000;
    std::size_t max_request_bytes = 1048576;
    int command_timeout_ms = 10000;
    std::uint32_t timeout_max_ms = 60000;
    std::uint32_t future_skew_ms = 30000;
    int frontend_wait_timeout_ms = 15000;
    int rate_limit_per_min = 120;
    int heartbeat_interval_ms = 5000;
    int heartbeat_timeout_ms = 30000;
    int status_stale_ms = 3000;
    int auth_timeout_ms = 5000;
    int challenge_ttl_ms = 5000;
    int session_ttl_seconds = 86400;
    int partition_months_ahead = 2;
    int partition_maintenance_interval_ms = 3600000;
    int worker_threads = 4;
    // Reserved legacy settings; M3 does not start these business services.
    int sensor_retention_days = 90;
    int log_retention_days = 30;
    std::string firmware_distribution_root = "/var/lib/km3-server/firmware";
    std::string firmware_download_base_url;
    static Config Load(const std::string& path);
    void Validate() const;
};

}  // namespace km3::server
