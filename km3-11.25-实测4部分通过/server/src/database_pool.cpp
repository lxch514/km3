#include "km3/server/database_pool.hpp"
#include <cstdlib>
#include <utility>

namespace km3::server {
namespace {
std::string ConnValue(const std::string& input) {
    std::string out = "'";
    for (char ch : input) {
        if (ch == '\\' || ch == '\'')
            out += '\\';
        out += ch;
    }
    return out + "'";
}
std::string ConnectionString(const DatabaseConfig& c) {
    std::string s = "host=" + ConnValue(c.host) + " port=" + std::to_string(c.port) +
                    " user=" + ConnValue(c.user) + " dbname=" + ConnValue(c.dbname) +
                    " connect_timeout=" + std::to_string(c.connect_timeout_seconds) +
                    " application_name=km3-server";
    if (!c.password_env.empty()) {
        if (auto p = std::getenv(c.password_env.c_str()))
            s += " password=" + ConnValue(p);
    }
    return s;
}
}  // namespace
struct DatabasePool::State {
    struct Slot {
        std::unique_ptr<pqxx::connection> connection;
        bool busy = false;
    };
    explicit State(DatabaseConfig c) : config(std::move(c)), slots(config.max_connections) {}
    DatabaseConfig config;
    std::vector<Slot> slots;
    std::mutex mutex;
    std::condition_variable available;
};
DatabasePool::DatabasePool(DatabaseConfig config) {
    // Validate before allocating slots, including callers that construct Store directly.
    if (config.max_connections == 0 || config.max_connections > 128 ||
        config.connect_timeout_seconds < 1 || config.connect_timeout_seconds > 60 ||
        config.acquire_timeout_ms < 1 || config.statement_timeout_ms < 1)
        throw StorageError(StorageErrorCode::InvalidInput, "invalid connection pool configuration");
    state_ = std::make_shared<State>(std::move(config));
}
const DatabaseConfig& DatabasePool::Configuration() const {
    return state_->config;
}
DatabasePool::Lease::Lease(std::shared_ptr<State> state, std::size_t index)
    : state_(std::move(state)), index_(index) {}
DatabasePool::Lease::~Lease() {
    Release();
}
DatabasePool::Lease::Lease(Lease&& other) noexcept
    : state_(std::move(other.state_)), index_(other.index_), discard_(other.discard_) {}
DatabasePool::Lease& DatabasePool::Lease::operator=(Lease&& other) noexcept {
    if (this != &other) {
        Release();
        state_ = std::move(other.state_);
        index_ = other.index_;
        discard_ = other.discard_;
    }
    return *this;
}
void DatabasePool::Lease::Discard() noexcept {
    discard_ = true;
}
pqxx::connection& DatabasePool::Lease::Connection() {
    if (!state_)
        throw StorageError(StorageErrorCode::InvalidInput, "empty database lease");
    return *state_->slots[index_].connection;
}
void DatabasePool::Lease::Release() noexcept {
    if (!state_)
        return;
    auto s = std::move(state_);
    {
        std::lock_guard<std::mutex> lock(s->mutex);
        auto& slot = s->slots[index_];
        if (discard_ || (slot.connection && !slot.connection->is_open()))
            slot.connection.reset();
        slot.busy = false;
    }
    s->available.notify_one();
}
DatabasePool::Lease DatabasePool::Acquire() {
    auto s = state_;
    std::size_t index = 0;
    {
        std::unique_lock<std::mutex> lock(s->mutex);
        bool found = s->available.wait_for(
            lock, std::chrono::milliseconds(s->config.acquire_timeout_ms), [&] {
                for (std::size_t i = 0; i < s->slots.size(); ++i)
                    if (!s->slots[i].busy) {
                        index = i;
                        return true;
                    }
                return false;
            });
        if (!found)
            throw StorageError(StorageErrorCode::PoolTimeout,
                               "database pool acquisition timed out");
        s->slots[index].busy = true;
    }
    Lease lease(s, index);
    try {
        auto& connection = s->slots[index].connection;
        if (!connection || !connection->is_open()) {
            connection = std::make_unique<pqxx::connection>(ConnectionString(s->config));
            pqxx::work tx(*connection);
            tx.exec("SET TIME ZONE 'UTC'");
            tx.exec("SET standard_conforming_strings=on");
            tx.exec("SET statement_timeout=" + std::to_string(s->config.statement_timeout_ms));
            tx.exec("SET lock_timeout=" + std::to_string(s->config.statement_timeout_ms));
            tx.exec("SET idle_in_transaction_session_timeout=" +
                    std::to_string(s->config.statement_timeout_ms));
            if (!s->config.schema.empty())
                tx.exec("SET search_path TO " + tx.quote_name(s->config.schema));
            tx.commit();
        }
    } catch (...) {
        lease.Discard();
        throw StorageError(StorageErrorCode::Unavailable, "database connection unavailable");
    }
    return lease;
}
}  // namespace km3::server
