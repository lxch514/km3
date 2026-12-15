#include "km3/server/storage.hpp"
#include "test_harness.hpp"
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <future>
#include <mutex>
#include <nlohmann/json.hpp>
#include <set>
#include <thread>
#include <unistd.h>

using namespace km3::server;
namespace {
std::unique_ptr<Store> store;
DatabaseConfig database;
std::filesystem::path migration_copy;
std::int64_t now_ms;
UserRecord user;
int migration_threads_ok = 0;
std::string Env(const char* key, const std::string& fallback) {
    auto v = std::getenv(key);
    return v ? std::string(v) : fallback;
}
std::int64_t Count(const std::string& query) {
    auto lease = store->Pool().Acquire();
    pqxx::work tx(lease.Connection());
    return tx.exec(query)[0][0].as<std::int64_t>();
}
CommandRecord MakeCommand(int n) {
    CommandRecord c;
    c.command_id = "019a4e00-0000-7000-8000-0000000000" +
                   (n < 10 ? std::string("0") : std::string()) + std::to_string(n);
    c.device_id = "storage-test-device";
    c.user_id = user.id;
    c.command_type = "mock.test";
    c.timeout_at_ms = now_ms + 60000;
    c.priority = 3;
    // The full envelope's original whitespace is authoritative, never the JSONB projection.
    c.envelope = "{ "
                 "\"type\":\"command\",\"id\":\"wire-id\",\"ts\":\"2026-11-06T00:00:00Z\","
                 "\"payload\":{\"command_id\":\"" +
                 c.command_id +
                 "\",\"sig\":\"unchanged\",\"command_seq\":\"18446744073709551615\",\"params\":{"
                 "\"value\":\"1\"}} }";
    return c;
}
}  // namespace
KM3_TEST(MigrationAtomicIdempotentChecksumAndConcurrent) {
    KM3_CHECK_EQ(migration_threads_ok, 2);
    KM3_CHECK_EQ(Count("SELECT count(*) FROM schema_migrations"), 2);
    {
        std::ofstream out(migration_copy / "0003_failure.sql");
        out << "BEGIN; CREATE TABLE rollback_sentinel(id int); SELECT * FROM "
               "missing_migration_table; COMMIT;";
    }
    bool failed = false;
    try {
        store->Migrate(migration_copy.string());
    } catch (const StorageError&) {
        failed = true;
    }
    KM3_CHECK(failed);
    KM3_CHECK_EQ(Count("SELECT count(*) FROM schema_migrations"), 2);
    KM3_CHECK_EQ(Count("SELECT count(*) FROM pg_tables WHERE schemaname=current_schema() AND "
                       "tablename='rollback_sentinel'"),
                 0);
    {
        std::ofstream out(migration_copy / "0003_failure.sql");
        out << "CREATE TABLE rollback_sentinel(id int);";
    }
    store->Migrate(migration_copy.string());
    store->Migrate(migration_copy.string());
    KM3_CHECK_EQ(Count("SELECT count(*) FROM schema_migrations"), 3);
    {
        std::ofstream out(migration_copy / "0002_mainframework.sql", std::ios::app);
        out << "\n-- tamper\n";
    }
    failed = false;
    try {
        store->Migrate(migration_copy.string());
    } catch (const StorageError&) {
        failed = true;
    }
    KM3_CHECK(failed);
    std::filesystem::copy_file("server/migrations/0002_mainframework.sql",
                               migration_copy / "0002_mainframework.sql",
                               std::filesystem::copy_options::overwrite_existing);
}
KM3_TEST(FirstAdministratorIsOneTimeAndRejectsAnyExistingUser) {
    UserRecord admin{0,
                     "first-admin-fixture",
                     "first-admin@example.invalid",
                     "$argon2id$fixture-only",
                     "superadmin",
                     "active"};
    auto first = store->CreateUser(admin, true);
    KM3_CHECK(first.id > 0);
    bool rejected = false;
    try {
        store->CreateUser(admin, true);
    } catch (const StorageError& error) {
        rejected = error.Code() == StorageErrorCode::Conflict;
    }
    KM3_CHECK(rejected);
    {
        auto lease = store->Pool().Acquire();
        pqxx::work tx(lease.Connection());
        tx.exec_params("UPDATE users SET role='viewer' WHERE id=$1", first.id);
        tx.commit();
    }
    rejected = false;
    try {
        store->CreateUser(admin, true);
    } catch (const StorageError& error) {
        rejected = error.Code() == StorageErrorCode::Conflict;
    }
    KM3_CHECK(rejected);
}
KM3_TEST(FuturePartitionsAndWritableReadiness) {
    store->EnsurePartitions(1796083200000LL, 3);  // 2026-12-01 UTC, through 2027-03
    store->EnsurePartitions(1801440000000LL, 2);  // advance without process restart
    auto lease = store->Pool().Acquire();
    pqxx::work tx(lease.Connection());
    tx.exec("INSERT INTO sensor_data(device_id,ts,sensor_type,value_num) "
            "VALUES('test','2026-12-31T23:59:59+00:00','test',1),('test','2027-01-01T00:00:00+00:"
            "00','test',2),('test','2027-03-01T00:00:00+00:00','test',3)");
    auto rows = tx.exec("SELECT count(*) FROM sensor_data");
    KM3_CHECK_EQ(rows[0][0].as<int>(), 3);
    tx.commit();
    // Release before taking a new pool lease.
    lease = DatabasePool::Lease();
    KM3_CHECK(store->ProbeWritable());
}
KM3_TEST(SessionsRevocationKeysAndExplicitAccess) {
    user = store->CreateUser(UserRecord{0, "storage-user", "storage@example.invalid",
                                        "$argon2id$fixture-only", "operator", "active"});
    KM3_CHECK(store->FindUser("storage-user").has_value());
    KM3_CHECK(!store->FindUser("absent"));
    store->CreateSession(std::string(64, 'a'), user.id, now_ms + 1000, "127.0.0.1");
    KM3_CHECK(store->FindSession(std::string(64, 'a'), now_ms).has_value());
    KM3_CHECK(!store->FindSession(std::string(64, 'a'), now_ms + 1000));
    KM3_CHECK(store->RevokeSession(std::string(64, 'a')));
    KM3_CHECK(!store->FindSession(std::string(64, 'a'), now_ms));
    DeviceRecord d;
    d.device_id = "storage-test-device";
    d.name = "storage fixture";
    d.model = "mock";
    store->UpsertDevice(d);
    KM3_CHECK(!store->HasDeviceAccess(user.id, d.device_id, "view"));
    store->GrantDeviceAccess(user.id, d.device_id, "view");
    KM3_CHECK(store->HasDeviceAccess(user.id, d.device_id, "view"));
    KM3_CHECK(!store->HasDeviceAccess(user.id, d.device_id, "control"));
    store->PutDeviceKey(d.device_id, std::string(64, '0'),
                        "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA=");
    KM3_CHECK(store->GetDeviceKey(d.device_id).has_value());
    store->PutUserKey(user.id, std::string(64, '1'), "untrusted-copy", "[]");
    KM3_CHECK_EQ(Count("SELECT count(*) FROM user_public_keys WHERE trusted=true"), 0);
    store->SetDeviceState(d.device_id, "online", now_ms, "{\"fresh\":true}", "[\"mock\"]");
    auto loaded = store->FindDevice(d.device_id);
    KM3_REQUIRE(loaded);
    KM3_CHECK_EQ(loaded->status, "online");
    KM3_CHECK_EQ(loaded->last_seen_ms, now_ms);
    bool rejected = false;
    try {
        store->Audit(user.id, "test", "device", "{\"nested\":{\"password\":\"secret\"}}");
    } catch (const StorageError&) {
        rejected = true;
    }
    KM3_CHECK(rejected);
    store->Audit(user.id, "test", "device", "{\"reason\":\"fixture\"}");
    KM3_CHECK_EQ(Count("SELECT count(*) FROM audit_logs"), 1);
}
KM3_TEST(OriginalEnvelopeDedupAttemptAndUnknownResult) {
    auto c = MakeCommand(1);
    KM3_CHECK_EQ(store->InsertCommand(c, 100), InsertCommandResult::Inserted);
    KM3_CHECK_EQ(store->InsertCommand(c, 100), InsertCommandResult::Duplicate);
    auto changed = c;
    changed.envelope += ' ';
    KM3_CHECK_EQ(store->InsertCommand(changed, 100), InsertCommandResult::Conflict);
    changed = c;
    changed.command_type = "other";
    KM3_CHECK_EQ(store->InsertCommand(changed, 100), InsertCommandResult::Conflict);
    auto loaded = store->FindCommand(c.command_id);
    KM3_REQUIRE(loaded);
    KM3_CHECK_EQ(loaded->envelope, c.envelope);
    KM3_CHECK_EQ(loaded->timeout_at_ms, c.timeout_at_ms);
    auto first = store->MarkSent(c.command_id, "initial", now_ms);
    KM3_REQUIRE(first);
    auto second = store->MarkSent(c.command_id, "reconnect", now_ms);
    KM3_REQUIRE(second);
    KM3_CHECK_EQ(second->number, 2);
    KM3_CHECK(store->RecordAck(*second, false, "EREPLAY", "retransmission rejected"));
    KM3_CHECK_EQ(store->FindCommand(c.command_id)->status, "sent");
    KM3_CHECK(store->RecordAck(*first, false, "EREPLAY", "late first receipt"));
    KM3_CHECK_EQ(store->FindCommand(c.command_id)->status, "sent");
    std::string result =
        R"({"success":false,"data":{"execution_state":"unknown","completion_basis":"unconfirmed","detail":"preserve"}})";
    KM3_CHECK(store->CompleteCommand(c.command_id, false, result));
    loaded = store->FindCommand(c.command_id);
    KM3_CHECK_EQ(loaded->status, "failed");
    KM3_CHECK_EQ(nlohmann::json::parse(loaded->result_json), nlohmann::json::parse(result));
    KM3_CHECK(!store->CompleteCommand(c.command_id, true, "{}"));
}
KM3_TEST(DatabaseDrivenTimeoutAndQueueBudget) {
    auto c = MakeCommand(2);
    c.timeout_at_ms = now_ms + 10;
    store->InsertCommand(c, 100);
    KM3_CHECK(store->MarkSent(c.command_id, "initial", now_ms).has_value());
    auto expired = store->ExpireCommands(now_ms + 10);
    KM3_CHECK_EQ(expired.size(), 1U);
    auto loaded = store->FindCommand(c.command_id);
    KM3_REQUIRE(loaded);
    KM3_CHECK_EQ(loaded->status, "failed");
    KM3_CHECK_EQ(nlohmann::json::parse(loaded->result_json)["data"]["execution_state"], "unknown");
    KM3_CHECK(store->ExpireCommands(now_ms + 10).empty());
    auto undispatched = MakeCommand(4);
    undispatched.timeout_at_ms = now_ms + 10;
    store->InsertCommand(undispatched, 100);
    auto pending_expired = store->ExpireCommands(now_ms + 10);
    KM3_CHECK_EQ(pending_expired.size(), 1U);
    KM3_CHECK_EQ(
        nlohmann::json::parse(
            store->FindCommand(undispatched.command_id)->result_json)["data"]["execution_state"],
        "failed");
    auto already_expired = MakeCommand(5);
    already_expired.status = "failed";
    already_expired.error_code = "ECOMMAND_TIMEOUT";
    already_expired.error_message = "signed deadline expired";
    store->InsertCommand(already_expired, 100);
    KM3_CHECK_EQ(
        nlohmann::json::parse(
            store->FindCommand(already_expired.command_id)->result_json)["data"]["execution_state"],
        "failed");
    KM3_CHECK(!store->MarkSent(c.command_id, "late", now_ms + 11));
    auto third = MakeCommand(3);
    KM3_CHECK_EQ(store->InsertCommand(third, 0), InsertCommandResult::QueueFull);
    third.priority = 1;
    bool rejected = false;
    try {
        store->InsertCommand(third, 100);
    } catch (const StorageError&) {
        rejected = true;
    }
    KM3_CHECK(rejected);
}
KM3_TEST(LateResultsPreserveTimeoutTerminalAndAreAudited) {
    auto success = MakeCommand(8);
    success.timeout_at_ms = now_ms + 10;
    store->InsertCommand(success, 100);
    store->MarkSent(success.command_id, "initial", now_ms);
    store->ExpireCommands(now_ms + 10);
    KM3_CHECK(!store->CompleteCommand(
        success.command_id, true,
        R"({"success":true,"data":{"execution_state":"confirmed","completion_basis":"feedback_reached"}})"));
    auto record = store->FindCommand(success.command_id);
    KM3_REQUIRE(record);
    // P1 explicitly replaces the former late-success-clears-timeout contract.
    KM3_CHECK_EQ(record->status, "failed");
    KM3_CHECK_EQ(record->error_code, "ECOMMAND_TIMEOUT");
    KM3_CHECK_EQ(record->error_message, "command deadline expired");
    KM3_CHECK(!store->CompleteCommand(success.command_id, false,
                                      R"({"success":false,"error_code":"EFAILED"})"));
    auto failure = MakeCommand(9);
    failure.timeout_at_ms = now_ms + 10;
    store->InsertCommand(failure, 100);
    store->MarkSent(failure.command_id, "initial", now_ms);
    store->ExpireCommands(now_ms + 10);
    KM3_CHECK(!store->CompleteCommand(
        failure.command_id, false,
        R"({"success":false,"error_code":"ECOMMAND_TIMEOUT","message":"device timeout","data":{"execution_state":"unknown","completion_basis":"unconfirmed"}})"));
    record = store->FindCommand(failure.command_id);
    KM3_REQUIRE(record);
    KM3_CHECK_EQ(record->status, "failed");
    KM3_CHECK_EQ(record->error_code, "ECOMMAND_TIMEOUT");
    KM3_CHECK_EQ(record->error_message, "command deadline expired");
    KM3_CHECK(Count("SELECT count(*) FROM audit_logs WHERE action='command_result_ignored'") >= 3);
    KM3_CHECK(!store->CompleteCommand(failure.command_id, true, "{}"));
}
KM3_TEST(ConcurrentCommandDedupAndEmergencyExclusion) {
    auto command = MakeCommand(6);
    std::atomic<int> inserted{0}, duplicate{0}, failed{0};
    std::vector<std::thread> threads;
    for (int i = 0; i < 8; ++i)
        threads.emplace_back([&] {
            try {
                auto result = store->InsertCommand(command, 100);
                if (result == InsertCommandResult::Inserted)
                    ++inserted;
                else if (result == InsertCommandResult::Duplicate)
                    ++duplicate;
                else
                    ++failed;
            } catch (...) {
                ++failed;
            }
        });
    for (auto& t : threads) t.join();
    KM3_CHECK_EQ(inserted.load(), 1);
    KM3_CHECK_EQ(duplicate.load(), 7);
    KM3_CHECK_EQ(failed.load(), 0);
    auto emergency = MakeCommand(7);
    emergency.priority = 1;
    emergency.status = "pending";
    KM3_CHECK_EQ(store->InsertCommand(emergency, 0), InsertCommandResult::Inserted);
    auto pending = store->PendingCommands(emergency.device_id, now_ms);
    bool found = false;
    for (auto& c : pending)
        if (c.command_id == emergency.command_id)
            found = true;
    KM3_CHECK(!found);
    KM3_CHECK(store->MarkSent(emergency.command_id, "emergency-after-send", now_ms));
}
KM3_TEST(EmergencyDelayedPersistenceAfterSweepKeepsActualSendAndEarlyResult) {
    auto emergency = MakeCommand(10);
    emergency.priority = 1;
    emergency.status = "pending";
    emergency.timeout_at_ms = now_ms + 10;
    store->InsertCommand(emergency, 0);
    store->ExpireCommands(now_ms + 11);
    KM3_CHECK_EQ(
        nlohmann::json::parse(
            store->FindCommand(emergency.command_id)->result_json)["data"]["execution_state"],
        "failed");
    auto attempt = store->MarkSent(emergency.command_id, "connection:delayed-emergency", now_ms);
    KM3_REQUIRE(attempt);
    KM3_CHECK_EQ(attempt->number, 1);
    auto persisted = store->FindCommand(emergency.command_id);
    KM3_REQUIRE(persisted);
    KM3_CHECK_EQ(persisted->status, "failed");
    KM3_CHECK_EQ(persisted->attempts, 1);
    KM3_CHECK_EQ(nlohmann::json::parse(persisted->result_json)["data"]["execution_state"],
                 "unknown");
    auto repeated =
        store->MarkSent(emergency.command_id, "connection:delayed-emergency", now_ms + 100);
    KM3_REQUIRE(repeated);
    KM3_CHECK_EQ(repeated->number, 1);
    KM3_CHECK(!store->CompleteCommand(
        emergency.command_id, true,
        R"({"success":true,"data":{"execution_state":"confirmed","completion_basis":"write_ack"}})"));
    KM3_CHECK_EQ(store->FindCommand(emergency.command_id)->status, "failed");
    KM3_CHECK_EQ(store->FindCommand(emergency.command_id)->attempts, 1);
    auto rejected = MakeCommand(11);
    rejected.priority = 1;
    rejected.status = "pending";
    rejected.timeout_at_ms = now_ms + 10;
    store->InsertCommand(rejected, 0);
    store->ExpireCommands(now_ms + 11);
    KM3_CHECK(!store->MarkSent(rejected.command_id, "connection:actually-late", now_ms + 11));
    auto ordinary = MakeCommand(12);
    ordinary.timeout_at_ms = now_ms + 10;
    store->InsertCommand(ordinary, 100);
    store->ExpireCommands(now_ms + 11);
    KM3_CHECK(!store->MarkSent(ordinary.command_id, "connection:ordinary-late-record", now_ms));
}
KM3_TEST(ConcurrentSameSourceDoesNotManufactureAttempts) {
    auto command = MakeCommand(13);
    store->InsertCommand(command, 100);
    std::atomic<int> correct{0};
    std::vector<std::thread> threads;
    for (int i = 0; i < 8; ++i)
        threads.emplace_back([&] {
            try {
                auto attempt = store->MarkSent(command.command_id, "connection:only-once", now_ms);
                if (attempt && attempt->number == 1)
                    ++correct;
            } catch (...) {
            }
        });
    for (auto& thread : threads) thread.join();
    KM3_CHECK_EQ(correct.load(), 8);
    KM3_CHECK_EQ(store->FindCommand(command.command_id)->attempts, 1);
    auto attempt = store->FindAttempt(command.command_id, "connection:only-once");
    KM3_REQUIRE(attempt);
    KM3_CHECK_EQ(attempt->number, 1);
    KM3_CHECK(!store->FindAttempt(command.command_id, "connection:wrong"));
    auto connection = store->Pool().Acquire();
    pqxx::work tx(connection.Connection());
    KM3_CHECK_EQ(tx.exec_params("SELECT count(*) FROM command_attempts WHERE command_id=$1::uuid",
                                command.command_id)[0][0]
                     .as<int>(),
                 1);
}
KM3_TEST(PerDeviceConcurrentDistinctIdsAndDuplicateQueueBudget) {
    DeviceRecord d;
    d.device_id = "bounded-queue-a";
    store->UpsertDevice(d);
    d.device_id = "bounded-queue-b";
    store->UpsertDevice(d);
    std::atomic<int> inserted{0}, full{0}, errors{0};
    std::vector<std::thread> threads;
    for (int i = 20; i < 44; ++i) {
        auto c = MakeCommand(i);
        c.device_id = "bounded-queue-a";
        threads.emplace_back([&, c] {
            try {
                const auto outcome = store->InsertCommand(c, 3);
                if (outcome == InsertCommandResult::Inserted) ++inserted;
                else if (outcome == InsertCommandResult::QueueFull) ++full;
                else ++errors;
            } catch (...) { ++errors; }
        });
    }
    for (auto& thread : threads) thread.join();
    KM3_CHECK_EQ(inserted.load(), 3);
    KM3_CHECK_EQ(full.load(), 21);
    KM3_CHECK_EQ(errors.load(), 0);
    const auto active = store->PendingCommands("bounded-queue-a", now_ms);
    KM3_REQUIRE(active.size() == 3);
    KM3_CHECK_EQ(store->InsertCommand(active.front(), 3), InsertCommandResult::Duplicate);
    auto other = MakeCommand(44);
    other.device_id = "bounded-queue-b";
    KM3_CHECK_EQ(store->InsertCommand(other, 3), InsertCommandResult::Inserted);
    KM3_CHECK_EQ(store->PendingCommands("bounded-queue-b", now_ms).size(), 1U);
}
KM3_TEST(OrdinaryDeviceAdvisoryLockDoesNotBlockStopOrOtherDevice) {
    auto connection = store->Pool().Acquire();
    pqxx::work lock(connection.Connection());
    lock.exec_params("SELECT pg_advisory_xact_lock(hashtextextended($1,0))",
                     "km3-ordinary-device:bounded-queue-a");
    auto ordinary = MakeCommand(45);
    ordinary.device_id = "bounded-queue-a";
    auto waiting = std::async(std::launch::async, [&] { return store->InsertCommand(ordinary, 100); });
    KM3_CHECK(waiting.wait_for(std::chrono::milliseconds(50)) == std::future_status::timeout);
    auto stop = MakeCommand(46);
    stop.device_id = ordinary.device_id;
    stop.priority = 1;
    stop.status = "pending";
    auto urgent = std::async(std::launch::async, [&] { return store->InsertCommand(stop, 0); });
    const bool bypass = urgent.wait_for(std::chrono::milliseconds(1000)) == std::future_status::ready;
    KM3_CHECK(bypass);
    auto other = MakeCommand(47);
    other.device_id = "bounded-queue-b";
    KM3_CHECK_EQ(store->InsertCommand(other, 100), InsertCommandResult::Inserted);
    lock.commit();
    KM3_CHECK_EQ(urgent.get(), InsertCommandResult::Inserted);
    KM3_CHECK_EQ(waiting.get(), InsertCommandResult::Inserted);
}
KM3_TEST(AllTerminalStatesPreserveResultAndIgnoredOutcomeAudit) {
    int index = 50;
    for (const auto& status : {"failed", "completed", "timeout", "cancelled"}) {
        auto command = MakeCommand(index++);
        store->InsertCommand(command, 100);
        {
            auto lease = store->Pool().Acquire();
            pqxx::work tx(lease.Connection());
            tx.exec_params("UPDATE device_commands SET status=$2,result='{\"preserve\":42}',"
                           "error_code='EFAILED',error_message='preserve-terminal' "
                           "WHERE command_id=$1::uuid", command.command_id, status);
            tx.commit();
        }
        auto snapshot = [&] {
            auto lease = store->Pool().Acquire();
            pqxx::work tx(lease.Connection());
            return tx.exec_params("SELECT row_to_json(c)::text FROM device_commands c "
                                  "WHERE command_id=$1::uuid", command.command_id)[0][0].as<std::string>();
        };
        const auto row_before = snapshot();
        auto before = store->FindCommand(command.command_id);
        KM3_CHECK(!store->CompleteCommand(command.command_id, true, R"({"success":true})"));
        KM3_CHECK_EQ(snapshot(), row_before);
        auto after = store->FindCommand(command.command_id);
        KM3_REQUIRE(before && after);
        KM3_CHECK_EQ(after->status, before->status);
        KM3_CHECK_EQ(after->result_json, before->result_json);
        KM3_CHECK_EQ(after->error_code, before->error_code);
        KM3_CHECK_EQ(after->error_message, before->error_message);
    }
}
KM3_TEST(ConcurrentLateResultsCannotRewriteAnExpiredTerminal) {
    auto command = MakeCommand(54);
    command.timeout_at_ms = now_ms + 1;
    store->InsertCommand(command, 100);
    store->MarkSent(command.command_id, "terminal-concurrency", now_ms);
    store->ExpireCommands(now_ms + 1);
    const auto before = store->FindCommand(command.command_id);
    std::atomic<int> ignored{0}, errors{0};
    std::vector<std::thread> threads;
    for (int n = 0; n < 8; ++n)
        threads.emplace_back([&, n] {
            try {
                if (!store->CompleteCommand(command.command_id, n % 2 == 0,
                    nlohmann::json{{"success", n % 2 == 0}, {"message", "late synthetic result"}}.dump()))
                    ++ignored;
            } catch (...) { ++errors; }
        });
    for (auto& thread : threads) thread.join();
    KM3_CHECK_EQ(ignored.load(), 8);
    KM3_CHECK_EQ(errors.load(), 0);
    const auto after = store->FindCommand(command.command_id);
    KM3_REQUIRE(before && after);
    KM3_CHECK_EQ(after->status, before->status);
    KM3_CHECK_EQ(after->result_json, before->result_json);
    KM3_CHECK_EQ(after->error_code, before->error_code);
    auto lease = store->Pool().Acquire();
    pqxx::work tx(lease.Connection());
    KM3_CHECK_EQ(tx.exec_params("SELECT count(*) FROM audit_logs WHERE action='command_result_ignored' "
                               "AND target=$1", command.command_id)[0][0].as<int>(), 8);
}
KM3_TEST(DatabaseStatementBudgetAndUnavailableSocket) {
    auto config = database;
    config.statement_timeout_ms = 30;
    DatabasePool bounded(config);
    auto lease = bounded.Acquire();
    bool canceled = false;
    try {
        pqxx::work tx(lease.Connection());
        tx.exec("SELECT pg_sleep(0.2)");
        tx.commit();
    } catch (const pqxx::sql_error& error) {
        canceled = error.sqlstate() == "57014";
    }
    KM3_CHECK(canceled);
    {
        pqxx::work tx(lease.Connection());
        KM3_CHECK_EQ(tx.exec("SELECT 1")[0][0].as<int>(), 1);
        tx.commit();
    }
    config.host = "/tmp/km3-no-postgres-" + std::to_string(getpid());
    DatabasePool unavailable(config);
    bool rejected = false;
    try {
        unavailable.Acquire();
    } catch (const StorageError& error) {
        rejected = error.Code() == StorageErrorCode::Unavailable;
    }
    KM3_CHECK(rejected);
}
KM3_TEST(PoolExclusiveLeaseBoundedWaitConcurrencyAndRecovery) {
    auto cfg = database;
    cfg.max_connections = 2;
    cfg.acquire_timeout_ms = 30;
    DatabasePool pool(cfg);
    {
        auto a = pool.Acquire();
        auto b = pool.Acquire();
        KM3_CHECK(&a.Connection() != &b.Connection());
        bool rejected = false;
        try {
            pool.Acquire();
        } catch (const StorageError& e) {
            rejected = e.Code() == StorageErrorCode::PoolTimeout;
        }
        KM3_CHECK(rejected);
    }
    std::atomic<int> ok{0};
    std::mutex mutex;
    std::set<int> active;
    std::atomic<bool> overlap{false};
    std::vector<std::thread> threads;
    for (int i = 0; i < 6; ++i)
        threads.emplace_back([&] {
            try {
                for (int j = 0; j < 6; ++j) {
                    auto lease = pool.Acquire();
                    pqxx::work tx(lease.Connection());
                    int pid = tx.exec("SELECT pg_backend_pid()")[0][0].as<int>();
                    {
                        std::lock_guard<std::mutex> guard(mutex);
                        if (!active.insert(pid).second)
                            overlap = true;
                    }
                    tx.exec("SELECT 1");
                    tx.commit();
                    {
                        std::lock_guard<std::mutex> guard(mutex);
                        active.erase(pid);
                    }
                    ++ok;
                }
            } catch (...) {
            }
        });
    for (auto& t : threads) t.join();
    KM3_CHECK_EQ(ok.load(), 36);
    KM3_CHECK(!overlap);
    // Terminate only a backend created by this fixture. No cluster/server restart.
    auto lease = store->Pool().Acquire();
    int victim = lease.Connection().backendpid();
    lease = DatabasePool::Lease();
    {
        auto other = pool.Acquire();
        pqxx::work tx(other.Connection());
        tx.exec_params("SELECT pg_terminate_backend($1)", victim);
        tx.commit();
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    bool observed = false;
    try {
        store->ProbeWritable();
    } catch (const StorageError&) {
        observed = true;
    }
    KM3_CHECK(observed);
    KM3_CHECK(store->ProbeWritable());
}
int main() {
    std::setvbuf(stdout, nullptr, _IOLBF, 0);
    if (Env("KM3_TEST_PG_ENABLE", "") != "1") {
        std::fprintf(stderr, "NOT RUN: real PostgreSQL16 fixture requires KM3_TEST_PG_ENABLE=1\n");
        return 77;
    }
    database.host = Env("KM3_TEST_PG_HOST", "/var/run/postgresql");
    database.port = static_cast<std::uint16_t>(std::stoi(Env("KM3_TEST_PG_PORT", "5432")));
    database.user = Env("KM3_TEST_PG_USER", Env("USER", ""));
    database.dbname = "km3_framework_test";
    database.password_env = "KM3_TEST_PG_PASSWORD";
    now_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                 std::chrono::system_clock::now().time_since_epoch())
                 .count();
    database.schema = "km3_m3_storage_" + std::to_string(getpid()) + "_" + std::to_string(now_ms);
    auto plain = database;
    plain.schema.clear();
    DatabasePool admin(plain);
    bool created = false;
    int rc = 1;
    migration_copy = std::filesystem::temp_directory_path() / database.schema;
    try {
        {
            auto lease = admin.Acquire();
            pqxx::work tx(lease.Connection());
            if (tx.exec("SHOW server_version_num")[0][0].as<int>() / 10000 != 16)
                throw std::runtime_error("PostgreSQL16 required");
            tx.exec("CREATE SCHEMA " + tx.quote_name(database.schema));
            tx.commit();
            created = true;
        }
        std::filesystem::create_directory(migration_copy);
        for (const auto& entry : std::filesystem::directory_iterator("server/migrations"))
            if (entry.path().extension() == ".sql")
                std::filesystem::copy_file(entry.path(), migration_copy / entry.path().filename());
        std::printf("fixture owner=%s db=%s schema=%s\n", database.user.c_str(),
                    database.dbname.c_str(), database.schema.c_str());
        auto owner_path = Env("KM3_STORAGE_OWNER_RECORD", "");
        if (!owner_path.empty()) {
            std::ofstream o(owner_path);
            o << nlohmann::json{{"database", database.dbname},
                                {"schema", database.schema},
                                {"owner", database.user},
                                {"pid", getpid()},
                                {"cleanup", "pending"}}
                     .dump(2)
              << '\n';
        }
        store = std::make_unique<Store>(database);
        std::atomic<int> migrated{0};
        std::vector<std::thread> runners;
        for (int i = 0; i < 2; ++i)
            runners.emplace_back([&] {
                try {
                    Store parallel(database);
                    parallel.Migrate(migration_copy.string());
                    ++migrated;
                } catch (const std::exception& e) {
                    std::fprintf(stderr, "migration parallel failure: %s\n", e.what());
                }
            });
        for (auto& t : runners) t.join();
        migration_threads_ok = migrated.load();
        rc = km3test::RunAll();
    } catch (const std::exception& e) {
        std::fprintf(stderr, "fixture failure: %s\n", e.what());
        rc = 1;
    }
    store.reset();
    bool cleanup_done = !created;
    if (created)
        try {
            auto lease = admin.Acquire();
            pqxx::work tx(lease.Connection());
            tx.exec("DROP SCHEMA " + tx.quote_name(database.schema) + " CASCADE");
            tx.commit();
            cleanup_done = true;
            std::printf("cleanup: own schema removed\n");
        } catch (const std::exception& e) {
            std::fprintf(stderr, "cleanup failure: %s\n", e.what());
            rc = 1;
        }
    std::filesystem::remove_all(migration_copy);
    const auto owner_path = Env("KM3_STORAGE_OWNER_RECORD", "");
    if (!owner_path.empty()) {
        std::ofstream o(owner_path);
        o << nlohmann::json{{"database", database.dbname},
                            {"schema", database.schema},
                            {"owner", database.user},
                            {"pid", getpid()},
                            {"cleanup",
                             cleanup_done ? (created ? "removed" : "not-created") : "failed"}}
                 .dump(2)
          << '\n';
    }
    return rc;
}
