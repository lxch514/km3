#include "shared_lys_client.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <csignal>
#include <deque>
#include <dlfcn.h>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <sys/file.h>
#include <vector>

namespace fs = std::filesystem;
using namespace shared_lys;

namespace {

constexpr unsigned kType = 41;
constexpr unsigned kIndex = 0;
constexpr unsigned kClassic = 1;
constexpr unsigned kFd = 0;
constexpr std::size_t kQueueLimit = 512;
volatile sig_atomic_t stopping = 0;

void Stop(int) { stopping = 1; }

class Fd {
public:
    Fd() = default;
    explicit Fd(int value) : value_(value) {}
    Fd(const Fd&) = delete;
    Fd& operator=(const Fd&) = delete;
    Fd(Fd&& other) noexcept : value_(other.value_) { other.value_ = -1; }
    Fd& operator=(Fd&& other) noexcept {
        if (this != &other) {
            Reset();
            value_ = other.value_;
            other.value_ = -1;
        }
        return *this;
    }
    ~Fd() { Reset(); }
    int Get() const { return value_; }
    void Reset() {
        if (value_ >= 0) ::close(value_);
        value_ = -1;
    }
private:
    int value_ = -1;
};

std::string ReadAttribute(const fs::path& path) {
    std::ifstream file(path);
    std::string value;
    std::getline(file, value);
    return value;
}

Fd Lock(const fs::path& path, const std::string& marker = {}) {
    Fd file(::open(path.c_str(), O_CREAT | O_RDWR | O_CLOEXEC | O_NOFOLLOW, 0600));
    struct stat info{};
    if (file.Get() < 0 || ::fstat(file.Get(), &info) != 0 ||
        !S_ISREG(info.st_mode) || info.st_nlink != 1)
        throw std::runtime_error("六叶树锁文件无效: " + path.string());
    if (::flock(file.Get(), LOCK_EX | LOCK_NB) != 0)
        throw std::runtime_error("六叶树已被其他程序占用: " + path.filename().string());
    if (!marker.empty()) {
        if (info.st_size == 0) {
            if (::write(file.Get(), marker.data(), marker.size()) != static_cast<ssize_t>(marker.size()))
                throw std::runtime_error("写六叶树锁标记失败");
        } else {
            std::array<char, 128> bytes{};
            const auto count = ::pread(file.Get(), bytes.data(), bytes.size(), 0);
            if (count != static_cast<ssize_t>(marker.size()) ||
                std::memcmp(bytes.data(), marker.data(), marker.size()) != 0)
                throw std::runtime_error("六叶树锁标记不匹配");
        }
    }
    return file;
}

std::vector<Fd> AcquireAdapter() {
    std::vector<fs::path> adapters;
    for (const auto& entry : fs::directory_iterator("/sys/bus/usb/devices")) {
        if (ReadAttribute(entry.path() / "idVendor") == "3068" &&
            ReadAttribute(entry.path() / "idProduct") == "0009")
            adapters.push_back(entry.path());
    }
    if (adapters.size() != 1)
        throw std::runtime_error("共享模式要求识别到一只 3068:0009 六叶树模块");
    const auto& usb = adapters.front();
    const fs::path directory = "/data/km3/hwtools/lys-ownership";
    if (fs::create_directories(directory)) fs::permissions(directory, fs::perms::owner_all);
    std::string topology = usb.filename().string();
    std::replace(topology.begin(), topology.end(), '.', '-');
    std::vector<Fd> locks;
    locks.push_back(Lock(directory / ("usb-port-v1-bus-" + topology + ".lock"), "km3-lys-physical-port-v1\n"));
    locks.push_back(Lock(directory / "index-41-0.lock", "km3-lys-ownership-v1\n"));
    locks.push_back(Lock(directory / "pmp4010-ch1.lock"));
    locks.push_back(Lock(directory / "p65max-ch0.lock"));

    std::ostringstream node;
    node << "/dev/bus/usb/" << std::setfill('0') << std::setw(3)
         << std::stoul(ReadAttribute(usb / "busnum")) << '/' << std::setw(3)
         << std::stoul(ReadAttribute(usb / "devnum"));
    struct stat target{};
    if (::stat(node.str().c_str(), &target) != 0 || !S_ISCHR(target.st_mode))
        throw std::runtime_error("六叶树 USB 节点已断开");
    for (const auto& process : fs::directory_iterator("/proc")) {
        const auto pid = process.path().filename().string();
        if (pid.empty() || pid.front() < '0' || pid.front() > '9' || pid == std::to_string(::getpid()))
            continue;
        std::error_code error;
        fs::directory_iterator files(process.path() / "fd", error);
        for (; !error && files != fs::directory_iterator(); files.increment(error)) {
            struct stat info{};
            if (::stat(files->path().c_str(), &info) == 0 && S_ISCHR(info.st_mode) && info.st_rdev == target.st_rdev)
                throw std::runtime_error("六叶树 USB 节点由进程 " + pid + " 持有");
        }
    }
    return locks;
}

class Hardware {
public:
    ~Hardware() {
        if (opened_) {
            for (unsigned channel : {kFd, kClassic}) {
                if (initialized_[channel]) stop_(kType, kIndex, channel);
            }
            close_(kType, kIndex);
        }
        if (sdk_) ::dlclose(sdk_);
        if (usb_) ::dlclose(usb_);
    }

    void Open() {
        locks_ = AcquireAdapter();
        usb_ = ::dlopen("libusb-1.0.so.0", RTLD_NOW | RTLD_GLOBAL);
        if (!usb_) throw std::runtime_error(::dlerror());
        sdk_ = ::dlopen("/root/km3/device/vendor/lys-sdk/lib/liblyscan.so", RTLD_NOW | RTLD_LOCAL);
        if (!sdk_) throw std::runtime_error(::dlerror());
        Load(open_, "LCAN_OpenDevice");
        Load(close_, "LCAN_CloseDevice");
        Load(init_, "LCAN_InitCANFD");
        Load(start_, "LCAN_Start");
        Load(stop_, "LCAN_Stop");
        Load(tx_, "LCAN_Transmit");
        Load(tx_fd_, "LCAN_TransmitFD");
        Load(rx_, "LCAN_Receive");
        Load(rx_fd_, "LCAN_ReceiveFD");
        if (open_(kType, kIndex) != LCAN_STATUS_OK)
            throw std::runtime_error("六叶树 SDK 打开失败或已被占用");
        opened_ = true;
        for (unsigned channel : {kClassic, kFd}) {
            LCAN_INITFD_CONFIG config{};
            config.abitBaudHz = 1000000;
            config.dbitBaudHz = 5000000;
            config.abit_timing = 0x01400106;
            config.dbit_timing = 0x00800001;
            config.fdEn = channel == kFd;
            config.isoEn = 1;
            if (init_(kType, kIndex, channel, &config) != LCAN_STATUS_OK)
                throw std::runtime_error("六叶树初始化失败 ch" + std::to_string(channel));
            initialized_[channel] = true;
            // 保持现有 IM57 的显式 Start 和 P65 的 InitCANFD 启动方式。
            if (channel == kClassic && start_(kType, kIndex, channel) != LCAN_STATUS_OK)
                throw std::runtime_error("六叶树经典 CAN 启动失败");
        }
    }

    unsigned Receive(LCAN_CAN_OBJ* frames, unsigned count) { return rx_(kType, kIndex, kClassic, frames, count, 0); }
    unsigned Receive(LCAN_CANFD_OBJ* frames, unsigned count) { return rx_fd_(kType, kIndex, kFd, frames, count, 0); }
    bool Send(LCAN_CAN_OBJ frame) { return tx_(kType, kIndex, kClassic, &frame, 1) == LCAN_STATUS_OK; }
    bool Send(LCAN_CANFD_OBJ frame) { return tx_fd_(kType, kIndex, kFd, &frame, 1) == LCAN_STATUS_OK; }

private:
    template<class Function>
    void Load(Function& function, const char* name) {
        function = reinterpret_cast<Function>(::dlsym(sdk_, name));
        if (!function) throw std::runtime_error(std::string("六叶树 SDK 缺少 ") + name);
    }

    void* usb_ = nullptr;
    void* sdk_ = nullptr;
    bool opened_ = false;
    std::array<bool, 2> initialized_{};
    std::vector<Fd> locks_;
    decltype(&LCAN_OpenDevice) open_{};
    decltype(&LCAN_CloseDevice) close_{};
    decltype(&LCAN_InitCANFD) init_{};
    decltype(&LCAN_Start) start_{};
    decltype(&LCAN_Stop) stop_{};
    decltype(&LCAN_Transmit) tx_{};
    decltype(&LCAN_TransmitFD) tx_fd_{};
    decltype(&LCAN_Receive) rx_{};
    decltype(&LCAN_ReceiveFD) rx_fd_{};
};

Role Destination(const LCAN_CAN_OBJ& frame) {
    if (frame.externFlag || frame.remoteFlag || frame.dataLen > 8)
        return Role::Idle;
    for (unsigned base : {0x580, 0x700, 0x80}) {
        if (frame.id >= base + 1 && frame.id <= base + 4) return Role::Pmp;
        if (frame.id == base + 5) return Role::Im57;
    }
    return Role::Idle;
}

bool Allowed(Role role, const LCAN_CAN_OBJ& frame) {
    if (frame.externFlag || frame.remoteFlag || frame.sendType != SEND_MODE_SINGLE)
        return false;
    if (role == Role::Im57 && frame.id == 0)
        return frame.dataLen == 2 && frame.data[0] == 1 && frame.data[1] == 5;
    if (frame.dataLen != 8) return false;
    if (role == Role::Im57) return frame.id == 0x605;
    return role == Role::Pmp && frame.id >= 0x601 && frame.id <= 0x604;
}

bool Allowed(const LCAN_CANFD_OBJ& frame) {
    return !frame.externFlag && !frame.remoteFlag && frame.id == 0 &&
           frame.flag == LCAN_CANFD_BRS && frame.sendType == SEND_MODE_SINGLE && frame.dataLen == 48;
}

class Listener {
public:
    explicit Listener(std::string path) : path_(std::move(path)) {}
    ~Listener() { if (bound_) ::unlink(path_.c_str()); }
    void Open() {
        const auto parent = fs::path(path_).parent_path();
        if (fs::create_directories(parent)) fs::permissions(parent, fs::perms::owner_all);
        if (::lstat(parent.c_str(), &info_) != 0 || !S_ISDIR(info_.st_mode) ||
            info_.st_uid != ::geteuid() || (info_.st_mode & 0077))
            throw std::runtime_error("共享六叶树运行目录权限无效");
        lock_ = Lock(parent / "server.lock");
        listener_ = Fd(::socket(AF_UNIX, SOCK_SEQPACKET | SOCK_NONBLOCK | SOCK_CLOEXEC, 0));
        if (listener_.Get() < 0) throw std::runtime_error("建立六叶树监听套接字失败");
        if (::lstat(path_.c_str(), &info_) == 0) {
            if (!S_ISSOCK(info_.st_mode) || info_.st_uid != ::geteuid() || ::unlink(path_.c_str()) != 0)
                throw std::runtime_error("六叶树套接字路径不可安全替换");
        }
        const auto address = Address(path_);
        if (::bind(listener_.Get(), reinterpret_cast<const sockaddr*>(&address), sizeof(address)) != 0)
            throw std::runtime_error("绑定六叶树套接字失败");
        bound_ = true;
        if (::chmod(path_.c_str(), 0600) != 0 || ::listen(listener_.Get(), 8) != 0)
            throw std::runtime_error("启动六叶树监听失败");
    }
    int Get() const { return listener_.Get(); }
private:
    std::string path_;
    struct stat info_{};
    Fd lock_;
    Fd listener_;
    bool bound_ = false;
};

struct Peer {
    Fd socket;
    Role role = Role::Idle;
    std::deque<Packet> queue;
    bool overflow = false;

    void Push(Packet frame) {
        if (queue.size() == kQueueLimit) {
            queue.clear();
            overflow = true;
        }
        queue.push_back(frame);
    }
};

template<class Adapter>
class Server {
public:
    Server(Adapter& adapter, int listener) : adapter_(adapter), listener_(listener) {}

    void Run() {
        using Clock = std::chrono::steady_clock;
        auto idle_since = Clock::now();
        while (!stopping) {
            std::array<pollfd, 9> pollers{};
            pollers[0] = {listener_, POLLIN, 0};
            for (std::size_t i = 0; i < peers_.size(); ++i)
                pollers[i + 1] = {peers_[i].socket.Get(), POLLIN, 0};
            if (::poll(pollers.data(), pollers.size(), 2) < 0 && errno != EINTR)
                throw std::runtime_error("共享六叶树轮询失败");
            for (std::size_t i = 0; i < peers_.size(); ++i) {
                if (pollers[i + 1].revents & (POLLHUP | POLLERR | POLLNVAL)) peers_[i] = Peer{};
                else if (pollers[i + 1].revents & POLLIN) Respond(peers_[i]);
            }
            if (pollers[0].revents & POLLIN) Accept();
            if (std::any_of(peers_.begin(), peers_.end(), [](const Peer& peer) { return peer.role != Role::Idle; })) {
                idle_since = Clock::now();
                Drain();
            } else if (Clock::now() - idle_since >= std::chrono::seconds(20)) {
                return;
            }
        }
    }

private:
    void Accept() {
        Fd accepted(::accept4(listener_, nullptr, nullptr, SOCK_NONBLOCK | SOCK_CLOEXEC));
        if (accepted.Get() < 0) return;
        for (auto& peer : peers_) {
            if (peer.socket.Get() < 0) {
                peer.socket = std::move(accepted);
                return;
            }
        }
    }

    void Respond(Peer& peer) {
        Packet request{};
        const auto n = ::recv(peer.socket.Get(), &request, sizeof(request), MSG_TRUNC | MSG_DONTWAIT);
        if (n != sizeof(request)) {
            if (n >= 0 || (errno != EAGAIN && errno != EINTR)) peer = Peer{};
            return;
        }
        Packet reply{};
        switch (request.op) {
        case Op::Probe: break;
        case Op::Open:
            if (peer.role != Role::Idle || (request.role != Role::P65 && request.role != Role::Pmp && request.role != Role::Im57)) {
                reply.status = Status::Invalid;
            } else if (std::any_of(peers_.begin(), peers_.end(), [&](const Peer& p) { return p.role == request.role; })) {
                reply.status = Status::Busy;
            } else {
                peer.role = request.role;
            }
            break;
        case Op::Send:
            if (stopping || Expired(request)) {
                reply.status = Status::IoError;
            } else if (peer.role == Role::P65 && Allowed(request.fd)) {
                reply.status = adapter_.Send(request.fd) ? Status::Ok : Status::IoError;
            } else if (Allowed(peer.role, request.classic)) {
                reply.status = adapter_.Send(request.classic) ? Status::Ok : Status::IoError;
            } else {
                reply.status = Status::Invalid;
            }
            break;
        case Op::Receive:
            if (peer.role == Role::Idle) {
                reply.status = Status::Invalid;
            } else if (peer.overflow) {
                peer.queue.clear();
                peer.overflow = false;
                reply.status = Status::IoError;
            } else if (peer.queue.empty()) {
                reply.status = Status::Empty;
            } else {
                reply = peer.queue.front();
                peer.queue.pop_front();
            }
            break;
        default: reply.status = Status::Invalid; break;
        }
        reply.op = request.op;
        reply.sequence = request.sequence;
        if (::send(peer.socket.Get(), &reply, sizeof(reply), MSG_NOSIGNAL | MSG_DONTWAIT) != sizeof(reply))
            peer = Peer{};
    }

    void Enqueue(Role role, Packet packet) {
        if (role == Role::Idle) return;
        for (auto& peer : peers_) {
            if (peer.role == role) peer.Push(packet);
        }
    }

    void Drain() {
        std::array<LCAN_CAN_OBJ, 32> classic{};
        std::array<LCAN_CANFD_OBJ, 32> fd{};
        const auto count_classic = adapter_.Receive(classic.data(), classic.size());
        const auto count_fd = adapter_.Receive(fd.data(), fd.size());
        if (count_classic > classic.size() || count_fd > fd.size())
            throw std::runtime_error("六叶树 SDK 接收失败");
        for (unsigned i = 0; i < count_classic; ++i) {
            Packet packet{};
            packet.classic = classic[i];
            Enqueue(Destination(classic[i]), packet);
        }
        for (unsigned i = 0; i < count_fd; ++i) {
            Packet packet{};
            packet.fd = fd[i];
            Enqueue(Role::P65, packet);
        }
    }

    Adapter& adapter_;
    int listener_;
    std::array<Peer, 8> peers_{};
};
} // namespace

int main(int argc, char** argv) {
    try {
        if (argc == 2 && std::string(argv[1]) == "--check") {
            Client client;
            return client.Probe(kSocketPath) ? 0 : 1;
        }
        if (argc != 1) throw std::runtime_error("用法: lys_test_gateway [--check]");
        ::umask(0077);
        struct sigaction action{};
        action.sa_handler = Stop;
        ::sigemptyset(&action.sa_mask);
        ::sigaction(SIGINT, &action, nullptr);
        ::sigaction(SIGTERM, &action, nullptr);
        ::sigaction(SIGHUP, &action, nullptr);
        Hardware hardware;
        hardware.Open();
        Listener listener(kSocketPath);
        listener.Open();
        std::cout << "共享六叶树就绪: ch0 CAN FD, ch1 经典 CAN" << std::endl;
        Server<Hardware>(hardware, listener.Get()).Run();
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
