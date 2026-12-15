#include "km3/server/storage.hpp"
#include <algorithm>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <map>
#include <openssl/evp.h>
#include <sstream>

namespace km3::server {
namespace {
bool IsAsciiLetter(char c) {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
}
bool IsDigit(char c) {
    return c >= '0' && c <= '9';
}
bool IsIdentifier(char c) {
    return IsAsciiLetter(c) || IsDigit(c) || c == '_';
}
bool IsSpace(char c) {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\v' || c == '\f';
}
bool DollarTag(const std::string& tag) {
    if (tag == "$$")
        return true;
    if (tag.size() < 3 || tag.front() != '$' || tag.back() != '$' ||
        (!IsAsciiLetter(tag[1]) && tag[1] != '_'))
        return false;
    return std::all_of(tag.begin() + 2, tag.end() - 1, IsIdentifier);
}
bool MigrationFilename(const std::string& name) {
    if (name.size() < 10 || name.substr(name.size() - 4) != ".sql" || name[4] != '_')
        return false;
    return std::all_of(name.begin(), name.begin() + 4, IsDigit) &&
           std::all_of(name.begin() + 5, name.end() - 4, IsIdentifier);
}
std::vector<std::string> Words(const std::string& text) {
    std::vector<std::string> words;
    for (std::size_t i = 0; i < text.size();) {
        while (i < text.size() && IsSpace(text[i])) ++i;
        const auto start = i;
        while (i < text.size() && !IsSpace(text[i])) ++i;
        if (i > start)
            words.push_back(text.substr(start, i - start));
    }
    return words;
}
// Split SQL only outside strings, quoted identifiers, comments and dollar-quoted bodies.
std::vector<std::string> Statements(const std::string& sql) {
    std::vector<std::string> out;
    std::string statement;
    for (std::size_t i = 0; i < sql.size();) {
        if (sql.compare(i, 2, "--") == 0) {
            auto end = sql.find('\n', i + 2);
            i = end == std::string::npos ? sql.size() : end + 1;
            statement += ' ';
            continue;
        }
        if (sql.compare(i, 2, "/*") == 0) {
            int depth = 1;
            i += 2;
            while (i < sql.size() && depth) {
                if (sql.compare(i, 2, "/*") == 0) {
                    ++depth;
                    i += 2;
                } else if (sql.compare(i, 2, "*/") == 0) {
                    --depth;
                    i += 2;
                } else
                    ++i;
            }
            if (depth)
                throw StorageError(StorageErrorCode::Migration, "unterminated migration comment");
            statement += ' ';
            continue;
        }
        char ch = sql[i];
        if (ch == '\'' || ch == '"') {
            const char quote = ch;
            const bool escape_string = quote == '\'' && i > 0 &&
                                       (sql[i - 1] == 'E' || sql[i - 1] == 'e') &&
                                       (i < 2 || (!IsIdentifier(sql[i - 2]) && sql[i - 2] != '_'));
            statement += sql[i++];
            bool closed = false;
            while (i < sql.size()) {
                char c = sql[i++];
                statement += c;
                if (c == quote) {
                    if (i < sql.size() && sql[i] == quote) {
                        statement += sql[i++];
                        continue;
                    }
                    closed = true;
                    break;
                }
                // Backslashes escape quotes only in PostgreSQL E'...' strings.
                if (escape_string && c == '\\' && i < sql.size())
                    statement += sql[i++];
            }
            if (!closed)
                throw StorageError(StorageErrorCode::Migration, "unterminated migration string");
            continue;
        }
        if (ch == '$') {
            auto end = sql.find('$', i + 1);
            if (end != std::string::npos) {
                std::string tag = sql.substr(i, end - i + 1);
                if (DollarTag(tag)) {
                    auto close = sql.find(tag, end + 1);
                    if (close == std::string::npos)
                        throw StorageError(StorageErrorCode::Migration,
                                           "unterminated migration function body");
                    statement += sql.substr(i, close + tag.size() - i);
                    i = close + tag.size();
                    continue;
                }
            }
        }
        if (ch == ';') {
            out.push_back(statement);
            statement.clear();
            ++i;
            continue;
        }
        statement += ch;
        ++i;
    }
    if (statement.find_first_not_of(" \r\n\t") != std::string::npos)
        out.push_back(statement);
    return out;
}
std::string UpperTrim(const std::string& s) {
    auto start = s.find_first_not_of(" \r\n\t");
    if (start == std::string::npos)
        return {};
    auto end = s.find_last_not_of(" \r\n\t");
    auto out = s.substr(start, end - start + 1);
    for (char& c : out)
        if (c >= 'a' && c <= 'z')
            c = static_cast<char>(c - 'a' + 'A');
    return out;
}
std::string Sha256(const std::string& bytes) {
    unsigned char digest[EVP_MAX_MD_SIZE];
    unsigned int n = 0;
    if (EVP_Digest(bytes.data(), bytes.size(), digest, &n, EVP_sha256(), nullptr) != 1)
        throw StorageError(StorageErrorCode::Migration, "migration SHA256 failed");
    std::ostringstream out;
    out << std::hex << std::setfill('0');
    for (unsigned int i = 0; i < n; ++i)
        out << std::setw(2) << static_cast<unsigned int>(digest[i]);
    return out.str();
}
constexpr long long kMigrationLock = 0x4b4d33534348454dLL;
class MigrationLock {
public:
    explicit MigrationLock(pqxx::connection& c) : connection_(c) {
        pqxx::nontransaction tx(c);
        tx.exec("SELECT pg_advisory_lock(" + std::to_string(kMigrationLock) + ")");
    }
    ~MigrationLock() {
        try {
            pqxx::nontransaction tx(connection_);
            tx.exec("SELECT pg_advisory_unlock(" + std::to_string(kMigrationLock) + ")");
        } catch (...) {
        }
    }

private:
    pqxx::connection& connection_;
};
}  // namespace
std::string MigrationBody(const std::string& sql) {
    auto parts = Statements(sql);
    parts.erase(std::remove_if(parts.begin(), parts.end(),
                               [](const auto& p) { return UpperTrim(p).empty(); }),
                parts.end());
    auto begin = [](const std::string& p) {
        const auto words = Words(UpperTrim(p));
        return words == std::vector<std::string>{"BEGIN"} ||
               words == std::vector<std::string>{"BEGIN", "WORK"} ||
               words == std::vector<std::string>{"BEGIN", "TRANSACTION"};
    };
    auto commit = [](const std::string& p) {
        const auto words = Words(UpperTrim(p));
        return words == std::vector<std::string>{"COMMIT"} ||
               words == std::vector<std::string>{"COMMIT", "WORK"} ||
               words == std::vector<std::string>{"COMMIT", "TRANSACTION"};
    };
    if (!parts.empty() && begin(parts.front())) {
        if (parts.size() < 2 || !commit(parts.back()))
            throw StorageError(StorageErrorCode::Migration,
                               "migration outer transaction is incomplete");
        parts.erase(parts.begin());
        parts.pop_back();
    }
    std::string out;
    for (const auto& p : parts) {
        const auto words = Words(UpperTrim(p));
        const auto first = words.empty() ? std::string() : words[0];
        const bool simple = first == "BEGIN" || first == "COMMIT" || first == "END" ||
                            first == "ROLLBACK" || first == "ABORT" || first == "SAVEPOINT" ||
                            first == "RELEASE";
        const bool paired = words.size() > 1 && words[1] == "TRANSACTION" &&
                            (first == "START" || first == "PREPARE" || first == "SET");
        if (simple || paired)
            throw StorageError(StorageErrorCode::Migration,
                               "migration contains transaction control");
        out += p + ";\n";
    }
    return out;
}
void Store::Migrate(const std::string& directory) {
    struct File {
        std::string name, bytes, hash;
    };
    std::map<std::string, File> files;
    try {
        for (const auto& entry : std::filesystem::directory_iterator(directory)) {
            const auto name = entry.path().filename().string();
            if (entry.path().extension() != ".sql")
                continue;
            if (!MigrationFilename(name))
                throw StorageError(StorageErrorCode::Migration, "invalid migration filename");
            std::ifstream in(entry.path(), std::ios::binary);
            std::string bytes((std::istreambuf_iterator<char>(in)), {});
            if (!in || bytes.empty())
                throw StorageError(StorageErrorCode::Migration, "cannot read migration file");
            const auto version = name.substr(0, 4);
            if (!files.emplace(version, File{name, bytes, Sha256(bytes)}).second)
                throw StorageError(StorageErrorCode::Migration, "duplicate migration version");
        }
        if (files.empty())
            throw StorageError(StorageErrorCode::Migration, "no migration files");
        auto lease = pool_.Acquire();
        auto& connection = lease.Connection();
        MigrationLock lock(connection);
        {
            pqxx::work tx(connection);
            tx.exec("CREATE TABLE IF NOT EXISTS schema_migrations(version VARCHAR(4) PRIMARY "
                    "KEY,filename TEXT NOT NULL,sha256 VARCHAR(64) NOT NULL,applied_at TIMESTAMPTZ "
                    "NOT NULL DEFAULT now())");
            auto records = tx.exec("SELECT version,filename,sha256 FROM schema_migrations");
            for (const auto& row : records) {
                auto f = files.find(row[0].as<std::string>());
                if (f == files.end() || f->second.name != row[1].as<std::string>() ||
                    f->second.hash != row[2].as<std::string>())
                    throw StorageError(StorageErrorCode::Migration,
                                       "migration checksum or history mismatch for version " +
                                           row[0].as<std::string>());
            }
            tx.commit();
        }
        for (const auto& pair : files) {
            pqxx::work tx(connection);
            if (!tx.exec_params("SELECT 1 FROM schema_migrations WHERE version=$1", pair.first)
                     .empty())
                continue;
            try {
                tx.exec(MigrationBody(pair.second.bytes));
                tx.exec_params(
                    "INSERT INTO schema_migrations(version,filename,sha256) VALUES($1,$2,$3)",
                    pair.first, pair.second.name, pair.second.hash);
                tx.commit();
            } catch (const pqxx::sql_error& error) {
                throw StorageError(StorageErrorCode::Migration,
                                   "migration " + pair.second.name +
                                       " failed; SQLSTATE=" + error.sqlstate());
            }
        }
    } catch (const StorageError&) {
        throw;
    } catch (const pqxx::broken_connection&) {
        throw StorageError(StorageErrorCode::Unavailable, "migration database connection lost");
    } catch (...) {
        throw StorageError(StorageErrorCode::Migration,
                           "migration failed; transaction rolled back");
    }
}
std::vector<MonthPartition> MonthlyPartitions(std::int64_t now_ms, int months_ahead) {
    if (now_ms < 0 || now_ms > 253402300799000LL || months_ahead < 0 || months_ahead > 24)
        throw StorageError(StorageErrorCode::InvalidInput, "invalid partition horizon");
    std::time_t seconds = static_cast<std::time_t>(now_ms / 1000);
    std::tm utc{};
    if (!gmtime_r(&seconds, &utc))
        throw StorageError(StorageErrorCode::InvalidInput, "partition time out of range");
    int year = utc.tm_year + 1900, month = utc.tm_mon + 1;
    auto date = [](int y, int m) {
        std::ostringstream s;
        s << std::setfill('0') << std::setw(4) << y << '-' << std::setw(2) << m
          << "-01T00:00:00+00:00";
        return s.str();
    };
    std::vector<MonthPartition> out;
    for (int i = 0; i <= months_ahead; ++i) {
        int next_y = year, next_m = month + 1;
        if (next_m == 13) {
            next_m = 1;
            ++next_y;
        }
        std::ostringstream name;
        name << "sensor_data_" << year << '_' << std::setw(2) << std::setfill('0') << month;
        out.push_back({name.str(), date(year, month), date(next_y, next_m)});
        year = next_y;
        month = next_m;
    }
    return out;
}
void Store::EnsurePartitions(std::int64_t now_ms, int months_ahead) {
    auto partitions = MonthlyPartitions(now_ms, months_ahead);
    try {
        auto lease = pool_.Acquire();
        pqxx::work tx(lease.Connection());
        tx.exec("SELECT pg_advisory_xact_lock(" + std::to_string(kMigrationLock) + ")");
        for (const auto& p : partitions)
            tx.exec("CREATE TABLE IF NOT EXISTS " + tx.quote_name(p.name) +
                    " PARTITION OF sensor_data FOR VALUES FROM (" + tx.quote(p.from_utc) +
                    ") TO (" + tx.quote(p.to_utc) + ")");
        tx.commit();
    } catch (const StorageError&) {
        throw;
    } catch (...) {
        throw StorageError(StorageErrorCode::Unavailable, "partition maintenance failed");
    }
}
}  // namespace km3::server
