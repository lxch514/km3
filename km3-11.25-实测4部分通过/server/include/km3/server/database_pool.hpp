#pragma once

#include "km3/server/config.hpp"
#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <pqxx/pqxx>
#include <stdexcept>
#include <string>
#include <vector>

namespace km3::server {

enum class StorageErrorCode { Unavailable, PoolTimeout, Conflict, Migration, InvalidInput };
class StorageError : public std::runtime_error {
public:
    StorageError(StorageErrorCode code, const std::string& message)
        : std::runtime_error(message), code_(code) {}
    StorageErrorCode Code() const noexcept { return code_; }

private:
    StorageErrorCode code_;
};

// Blocking API: call only from application worker threads, never an Asio event loop.
// A lease uniquely owns one connection; create transactions only inside its lifetime.
class DatabasePool {
    struct State;

public:
    class Lease {
    public:
        Lease() = default;
        ~Lease();
        Lease(Lease&&) noexcept;
        Lease& operator=(Lease&&) noexcept;
        Lease(const Lease&) = delete;
        Lease& operator=(const Lease&) = delete;
        pqxx::connection& Connection();
        void Discard() noexcept;

    private:
        friend class DatabasePool;
        Lease(std::shared_ptr<State> state, std::size_t index);
        void Release() noexcept;
        std::shared_ptr<State> state_;
        std::size_t index_ = 0;
        bool discard_ = false;
    };
    explicit DatabasePool(DatabaseConfig config);
    Lease Acquire();
    const DatabaseConfig& Configuration() const;

private:
    std::shared_ptr<State> state_;
};

}  // namespace km3::server
