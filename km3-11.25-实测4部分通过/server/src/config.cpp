#include "km3/server/config.hpp"
#include <boost/asio/ip/address.hpp>
#include <fstream>
#include <limits>
#include <nlohmann/json.hpp>
#include <set>
#include <stdexcept>
#include <type_traits>

namespace km3::server {
namespace {
using Json = nlohmann::json;
void Keys(const Json& j, std::initializer_list<const char*> names) {
    if (!j.is_object())
        throw std::runtime_error("config section must be object");
    std::set<std::string> allowed;
    for (auto n : names) allowed.insert(n);
    for (auto i = j.begin(); i != j.end(); ++i)
        if (!allowed.count(i.key()))
            throw std::runtime_error("unknown config field: " + i.key());
}
template <class T>
void Read(const Json& j, const char* key, T& value) {
    if (!j.contains(key))
        return;
    if constexpr (std::is_integral_v<T>) {
        const auto& number = j.at(key);
        if (!number.is_number_integer())
            throw std::runtime_error("config integer has invalid type");
        if (number.is_number_unsigned()) {
            if (number.get<std::uint64_t>() >
                static_cast<std::uint64_t>(std::numeric_limits<T>::max()))
                throw std::runtime_error("config integer out of range");
        } else {
            const auto signed_value = number.get<std::int64_t>();
            if constexpr (std::is_unsigned_v<T>) {
                if (signed_value < 0)
                    throw std::runtime_error("config integer has invalid sign");
            } else if (signed_value < std::numeric_limits<T>::min() ||
                       signed_value > std::numeric_limits<T>::max())
                throw std::runtime_error("config integer out of range");
        }
    }
    value = j.at(key).get<T>();
}
std::uint16_t Port(const Json& j, const char* key, std::uint16_t old) {
    if (!j.contains(key))
        return old;
    if (!j.at(key).is_number_integer())
        throw std::runtime_error("config port must be integer");
    const auto p = j.at(key).get<std::int64_t>();
    if (p < 0 || p > 65535)
        throw std::runtime_error("config port out of range");
    return static_cast<std::uint16_t>(p);
}
}  // namespace
Config Config::Load(const std::string& path) {
    try {
        std::ifstream stream(path);
        if (!stream)
            throw std::runtime_error("cannot open server configuration");
        Json j;
        stream >> j;
        Keys(j, {"server", "database", "storage", "limits", "notice", "firmware"});
        Config c;
        if (j.contains("server")) {
            auto s = j.at("server");
            Keys(s, {"listen", "port", "api_prefix", "tls", "environment", "worker_threads",
                     "heartbeat_interval_ms", "heartbeat_timeout_ms", "status_stale_ms",
                     "auth_timeout_ms", "challenge_ttl_ms", "session_ttl_seconds"});
            Read(s, "listen", c.listen);
            c.port = Port(s, "port", c.port);
            Read(s, "api_prefix", c.api_prefix);
            Read(s, "environment", c.environment);
            Read(s, "worker_threads", c.worker_threads);
            Read(s, "heartbeat_interval_ms", c.heartbeat_interval_ms);
            Read(s, "heartbeat_timeout_ms", c.heartbeat_timeout_ms);
            Read(s, "status_stale_ms", c.status_stale_ms);
            Read(s, "auth_timeout_ms", c.auth_timeout_ms);
            Read(s, "challenge_ttl_ms", c.challenge_ttl_ms);
            Read(s, "session_ttl_seconds", c.session_ttl_seconds);
            if (s.contains("tls")) {
                Keys(s["tls"], {"enabled", "cert_file", "key_file"});
                if (s["tls"].value("enabled", false))
                    throw std::runtime_error(
                        "server.tls.enabled must be false: TLS terminates at nginx");
            }
        }
        if (j.contains("database")) {
            Keys(j["database"], {"postgres"});
            if (j["database"].contains("postgres")) {
                auto d = j["database"]["postgres"];
                Keys(d, {"host", "port", "user", "dbname", "password_env", "max_connections",
                         "connect_timeout_seconds", "acquire_timeout_ms", "statement_timeout_ms",
                         "schema"});
                Read(d, "host", c.database.host);
                c.database.port = Port(d, "port", c.database.port);
                Read(d, "user", c.database.user);
                Read(d, "dbname", c.database.dbname);
                Read(d, "password_env", c.database.password_env);
                Read(d, "max_connections", c.database.max_connections);
                Read(d, "connect_timeout_seconds", c.database.connect_timeout_seconds);
                Read(d, "acquire_timeout_ms", c.database.acquire_timeout_ms);
                Read(d, "statement_timeout_ms", c.database.statement_timeout_ms);
                Read(d, "schema", c.database.schema);
            }
        }
        if (j.contains("storage")) {
            auto s = j["storage"];
            Keys(s,
                 {"data_root", "migrations_path", "partition_months_ahead", "sensor_retention_days",
                  "log_retention_days", "partition_maintenance_interval_ms"});
            Read(s, "data_root", c.data_root);
            Read(s, "migrations_path", c.migrations_path);
            Read(s, "partition_months_ahead", c.partition_months_ahead);
            Read(s, "partition_maintenance_interval_ms", c.partition_maintenance_interval_ms);
            Read(s, "sensor_retention_days", c.sensor_retention_days);
            Read(s, "log_retention_days", c.log_retention_days);
        }
        if (j.contains("limits")) {
            auto l = j["limits"];
            Keys(l, {"max_command_queue", "max_request_bytes", "command_timeout_ms",
                     "frontend_wait_timeout_ms", "rate_limit_per_min", "timeout_max_ms", "future_skew_ms"});
            Read(l, "max_command_queue", c.max_command_queue);
            Read(l, "max_request_bytes", c.max_request_bytes);
            Read(l, "command_timeout_ms", c.command_timeout_ms);
            Read(l, "timeout_max_ms", c.timeout_max_ms);
            Read(l, "future_skew_ms", c.future_skew_ms);
            Read(l, "frontend_wait_timeout_ms", c.frontend_wait_timeout_ms);
            Read(l, "rate_limit_per_min", c.rate_limit_per_min);
        }
        if (j.contains("firmware")) {
            Keys(j["firmware"], {"distribution_root", "download_base_url"});
            Read(j["firmware"], "distribution_root", c.firmware_distribution_root);
            Read(j["firmware"], "download_base_url", c.firmware_download_base_url);
        }
        if (j.contains("notice"))
            Keys(j["notice"], {"_no_docker", "_session"});
        c.Validate();
        return c;
    } catch (const nlohmann::json::exception&) {
        throw std::runtime_error("invalid server configuration value or JSON");
    }
}
void Config::Validate() const {
    boost::system::error_code ec;
    auto address = boost::asio::ip::make_address(listen, ec);
    if (ec || address.is_unspecified() || address.is_multicast())
        throw std::runtime_error("server.listen requires explicit unicast address");
    if ((port == 0 && !address.is_loopback()) || api_prefix.empty() || api_prefix[0] != '/' ||
        api_prefix.back() == '/' || api_prefix.find_first_of("?# \r\n") != std::string::npos)
        throw std::runtime_error("invalid server endpoint configuration");
    if (environment != "test" && environment != "demo" && environment != "prod")
        throw std::runtime_error("invalid environment");
    if (data_root.empty() || data_root[0] != '/' || migrations_path.empty())
        throw std::runtime_error("storage path must be configured");
    if (database.host.empty() || database.user.empty() || database.dbname.empty() ||
        database.port == 0 || database.max_connections == 0 || database.max_connections > 128 ||
        database.connect_timeout_seconds < 1 || database.connect_timeout_seconds > 60 ||
        database.acquire_timeout_ms < 1 || database.statement_timeout_ms < 1)
        throw std::runtime_error("invalid postgres configuration");
    if (max_command_queue == 0 || max_command_queue > 1000000 || max_request_bytes < 1024 ||
        max_request_bytes > 16777216 || command_timeout_ms < 1 || frontend_wait_timeout_ms < 1 ||
        timeout_max_ms == 0 || rate_limit_per_min < 1 || worker_threads < 4 || worker_threads > 64 ||
        heartbeat_interval_ms < 1 || heartbeat_timeout_ms <= heartbeat_interval_ms ||
        status_stale_ms < 1 || auth_timeout_ms < 1 || challenge_ttl_ms < 1 ||
        session_ttl_seconds < 1 || partition_months_ahead < 1 || partition_months_ahead > 24 ||
        partition_maintenance_interval_ms < 1000 || partition_maintenance_interval_ms > 86400000 ||
        sensor_retention_days < 1 || log_retention_days < 1)
        throw std::runtime_error("invalid server budget configuration");
}
}  // namespace km3::server
