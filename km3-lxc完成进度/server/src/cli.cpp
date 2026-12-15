#include "km3/security.hpp"
#include "km3/server/application.hpp"
#include "km3/server/auth.hpp"
#include <iostream>
#include <sodium.h>
#include <stdexcept>
#include <termios.h>
#include <unistd.h>
namespace km3::server {
namespace {
class EchoGuard {
public:
    explicit EchoGuard(bool terminal) {
        if (terminal && tcgetattr(STDIN_FILENO, &original_) == 0) {
            auto hidden = original_;
            hidden.c_lflag &= ~ECHO;
            if (tcsetattr(STDIN_FILENO, TCSAFLUSH, &hidden) != 0)
                throw std::runtime_error("cannot disable terminal echo");
            active_ = true;
        } else if (terminal)
            throw std::runtime_error("cannot inspect terminal echo");
    }
    ~EchoGuard() {
        if (active_)
            tcsetattr(STDIN_FILENO, TCSAFLUSH, &original_);
    }

private:
    termios original_{};
    bool active_ = false;
};
}  // namespace
std::optional<int> RunCli(Store& store, const Config& config, const std::vector<std::string>& args,
                          std::istream& input, std::ostream& output, std::ostream& error) {
    if (args.empty())
        return std::nullopt;
    try {
        if (args[0] == "--migrate-only" && args.size() == 1) {
            store.Migrate(config.migrations_path);
            store.EnsurePartitions(WallTimeMs(), config.partition_months_ahead);
            output << "数据库迁移完成\n";
            return 0;
        }
        if (args[0] == "--create-admin" && args.size() == 3) {
            UserRecord user;
            user.username = args[1];
            user.email = args[2];
            user.role = "superadmin";
            output << "请输入管理员密码：" << std::flush;
            std::string password;
            {
                EchoGuard guard(&input == &std::cin && isatty(STDIN_FILENO));
                if (!std::getline(input, password))
                    throw std::runtime_error("password input failed");
            }
            output << '\n';
            try {
                user.password_hash = HashPassword(password);
            } catch (...) {
                sodium_memzero(password.data(), password.size());
                throw;
            }
            sodium_memzero(password.data(), password.size());
            password.clear();
            auto created = store.CreateUser(user, true);
            store.Audit(created.id, "first_admin_created", "user", "{}");
            output << "管理员已创建\n";
            return 0;
        }
        if (args[0] == "--register-device" && args.size() == 5) {
            DeviceRecord device;
            device.device_id = args[1];
            device.name = args[2];
            device.model = args[3];
            device.environment = args[4];
            if (device.environment != config.environment)
                throw std::invalid_argument("environment mismatch");
            store.UpsertDevice(device);
            store.Audit(std::nullopt, "device_registered", device.device_id, "{}");
            output << "设备已登记\n";
            return 0;
        }
        if (args[0] == "--device-public-key" && args.size() == 3) {
            auto raw = security::DecodeBase64(args[2]);
            if (!raw || raw.value().size() != 32 || !store.FindDevice(args[1]))
                throw std::invalid_argument("invalid device or raw public key");
            const auto fingerprint = TokenHash(
                std::string(reinterpret_cast<const char*>(raw.value().data()), raw.value().size()));
            store.PutDeviceKey(args[1], fingerprint, args[2]);
            store.Audit(std::nullopt, "device_key_registered", args[1], "{}");
            output << "设备公钥已登记，SHA256=" << fingerprint << '\n';
            return 0;
        }
        if (args[0] == "--grant-device" && args.size() == 4) {
            auto user = store.FindUser(args[1]);
            if (!user || (args[3] != "view" && args[3] != "control" && args[3] != "estop"))
                throw std::invalid_argument("invalid user or scope");
            store.GrantDeviceAccess(user->id, args[2], args[3]);
            store.Audit(user->id, "device_access_granted", args[2], "{}");
            output << "设备权限已登记\n";
            return 0;
        }
        error << "无效参数。使用 --create-admin USERNAME EMAIL、--register-device DEVICE NAME "
                 "MODEL ENV、"
                 "--device-public-key DEVICE BASE64RAW32、--grant-device USERNAME DEVICE SCOPE 或 "
                 "--migrate-only\n";
        return 2;
    } catch (const std::exception&) {
        // Providers may include SQL input; never echo exception text or secret-bearing argv.
        error << "操作失败，请检查配置、重复用户及数据库状态\n";
        return 1;
    }
}
}  // namespace km3::server
