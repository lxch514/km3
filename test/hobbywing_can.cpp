/**
*编译 g++ -std=c++11 -o hobbywing_can hobbywing_can.cpp -pthread
*设置ID  ./hobbywing_can can0 --set-id 0x7D 0x02 2

*改波特率
* 第一步：板卡先保持在 500K

ip link set can0 down
ip link set can0 type can bitrate 500000 sample-point 0.833
ip link set can0 up

ip -details link show can0

**第二步：发修改波特率指令**

 ./hobbywing_can can0 --set-baud 0x02 0

**第三步：给电调彻底断电，再上电**

**第四步：板卡切到 1M**

ip link set can0 down
ip link set can0 type can bitrate 1000000 sample-point 0.833
ip link set can0 up

**第五步：验证**
./hobbywing_can can0 --zero
./hobbywing_can can0 --set-id 0x7D 0x02 2
./hobbywing_can can0 --run 0x01 1000 1000 1000 1000

*pkill -9 hobbywing_can
 */


#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <iostream>
#include <linux/can.h>
#include <linux/can/raw.h>
#include <net/if.h>
#include <sstream>
#include <stdexcept>
#include <string>
#include <sys/select.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>
#include <vector>

namespace hw {
constexpr uint8_t PRIORITY_HIGHEST = 0;
constexpr uint8_t PRIORITY_MEDIUM = 16;

constexpr uint16_t MSG_ESC_THR_READY_CONTROL = 20012; // 0x4E2C
constexpr uint16_t MSG_GET_ESC_ID = 20013;            // 0x4E2D
constexpr uint16_t MSG_RAW_COMMAND = 20100;           // 0x4E84

constexpr uint8_t SRV_SET_ID = 210;          // 0xD2
constexpr uint8_t SRV_THROTTLE_SELECT = 215; // 0xD7
constexpr uint8_t SRV_SET_BAUD = 211;        // 0xD3

constexpr uint8_t SRC_NODE_ID = 0x64;
constexpr int CONTROL_PERIOD_MS = 20; // 50Hz

// 缓起缓停：总开关、每档油门增量、每档间隔毫秒
constexpr bool RAMP_ENABLE = true;
constexpr uint16_t RAMP_STEP = 50;   // 每档增加或减少的油门值
constexpr int RAMP_PERIOD_MS = 100;   // 每档持续的时间，100ms 即为每 0.1 秒一档

uint32_t message_id(uint8_t priority, uint16_t msg_type_id, uint8_t source_node_id) {
    return (uint32_t(priority & 0x1F) << 24) |
           (uint32_t(msg_type_id) << 8) |
           (source_node_id & 0x7F);
}

uint32_t service_request_id(uint8_t priority,
                            uint8_t service_type_id,
                            uint8_t destination_node_id,
                            uint8_t source_node_id) {
    return (uint32_t(priority & 0x1F) << 24) |
           (uint32_t(service_type_id) << 16) |
           (1U << 15) |
           (uint32_t(destination_node_id & 0x7F) << 8) |
           (1U << 7) |
           (source_node_id & 0x7F);
}

uint8_t tail_byte(uint8_t transfer_id) {
    return uint8_t(0xC0 | (transfer_id & 0x1F));
}

std::vector<uint8_t> pack4_throttle(uint16_t ch0, uint16_t ch1, uint16_t ch2, uint16_t ch3) {
    uint16_t v[4] = {
        uint16_t(ch0 & 0x3FFF),
        uint16_t(ch1 & 0x3FFF),
        uint16_t(ch2 & 0x3FFF),
        uint16_t(ch3 & 0x3FFF),
    };

    std::vector<int> bits;
    bits.reserve(56);

    for (int k = 0; k < 4; ++k) {
        uint8_t lo = uint8_t(v[k] & 0xFF);
        uint8_t hi = uint8_t((v[k] >> 8) & 0x3F);

        for (int b = 7; b >= 0; --b) bits.push_back((lo >> b) & 1);
        for (int b = 5; b >= 0; --b) bits.push_back((hi >> b) & 1);
    }

    std::vector<uint8_t> out(7, 0);

    for (int i = 0; i < 56; ++i) {
        out[i / 8] = uint8_t((out[i / 8] << 1) | bits[i]);
    }
    return out;
}

// 油门斜坡：当前值按固定斜率逼近目标值
struct ThrottleRamp {
    uint16_t now[4] = {0, 0, 0, 0};
    uint16_t goal[4] = {0, 0, 0, 0};

    void set_goal(uint16_t ch0, uint16_t ch1, uint16_t ch2, uint16_t ch3) {
        goal[0] = ch0;
        goal[1] = ch1;
        goal[2] = ch2;
        goal[3] = ch3;
    }

    void goal_zero() { set_goal(0, 0, 0, 0); }

    bool settled() const {
        return now[0] == goal[0] && now[1] == goal[1] &&
               now[2] == goal[2] && now[3] == goal[3];
    }

    bool at_zero() const {
        return now[0] == 0 && now[1] == 0 && now[2] == 0 && now[3] == 0;
    }

    // 推进 elapsed_ms 毫秒，返回本次是否有档位变化
    bool tick(int elapsed_ms) {
        const uint16_t before[4] = {now[0], now[1], now[2], now[3]};

        if (!RAMP_ENABLE) {
            for (int i = 0; i < 4; ++i) now[i] = goal[i];
        } else {
            acc_ms_ += elapsed_ms;
            while (acc_ms_ >= RAMP_PERIOD_MS) {
                acc_ms_ -= RAMP_PERIOD_MS;
                for (int i = 0; i < 4; ++i) {
                    const int diff = int(goal[i]) - int(now[i]);
                    if (diff > int(RAMP_STEP)) {
                        now[i] = uint16_t(int(now[i]) + int(RAMP_STEP));
                    } else if (diff < -int(RAMP_STEP)) {
                        now[i] = uint16_t(int(now[i]) - int(RAMP_STEP));
                    } else {
                        now[i] = goal[i];
                    }
                }
            }
        }

        return before[0] != now[0] || before[1] != now[1] ||
               before[2] != now[2] || before[3] != now[3];
    }

private:
    int acc_ms_ = 0;
};
} // namespace hw

static std::atomic<bool> running{true};

void on_signal(int) {
    running = false;
}

bool stdin_line_ready() {
    fd_set rfds;
    FD_ZERO(&rfds);
    FD_SET(STDIN_FILENO, &rfds);

    struct timeval tv {};
    int ret = select(STDIN_FILENO + 1, &rfds, nullptr, nullptr, &tv);
    return ret > 0 && FD_ISSET(STDIN_FILENO, &rfds);
}

int open_can(const std::string& ifname) {
    int fd = socket(PF_CAN, SOCK_RAW, CAN_RAW);
    if (fd < 0) throw std::runtime_error("socket(PF_CAN) failed");

    struct ifreq ifr {};
    std::snprintf(ifr.ifr_name, sizeof(ifr.ifr_name), "%s", ifname.c_str());
    if (ioctl(fd, SIOCGIFINDEX, &ifr) < 0) {
        close(fd);
        throw std::runtime_error("SIOCGIFINDEX failed for " + ifname);
    }

    struct sockaddr_can addr {};
    addr.can_family = AF_CAN;
    addr.can_ifindex = ifr.ifr_ifindex;
    if (bind(fd, reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr)) < 0) {
        close(fd);
        throw std::runtime_error("bind() failed for " + ifname);
    }
    return fd;
}

void send_ext_frame(int fd, uint32_t can_id_29, const std::vector<uint8_t>& data) {
    if (data.size() > 8) throw std::runtime_error("CAN payload cannot exceed 8 bytes");

    struct can_frame frame {};
    frame.can_id = (can_id_29 & CAN_EFF_MASK) | CAN_EFF_FLAG;
    frame.can_dlc = data.size();
    std::memcpy(frame.data, data.data(), data.size());

    for (;;) {
        ssize_t n = write(fd, &frame, sizeof(frame));
        if (n == sizeof(frame)) return;

        if (errno == ENOBUFS || errno == EAGAIN) {
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
            continue;
        }

        throw std::runtime_error(std::string("write(can_frame) failed: ") + std::strerror(errno));
    }
}

uint16_t parse_throttle(const char* s) {
    int v = std::stoi(s, nullptr, 0);
    if (v < 0 || v > 8191) throw std::runtime_error("throttle must be 0..8191");
    return uint16_t(v);
}

uint8_t parse_node_id(const char* s) {
    int v = std::stoi(s, nullptr, 0);
    if (v < 1 || v > 0x7D) throw std::runtime_error("ESC ID must be 1..0x7D");
    return uint8_t(v);
}

uint8_t parse_baud(const char* s) {
    int v = std::stoi(s, nullptr, 0);

    if (v < 0 || v > 5) {
        throw std::runtime_error(
            "BAUD must be "
            "0(1M), "
            "1(500K), "
            "2(250K), "
            "3(200K), "
            "4(100K), "
            "5(50K)"
        );
    }

    return uint8_t(v);
}

void send_ready(int fd, uint8_t& tid, bool enable) {
    uint32_t id = hw::message_id(hw::PRIORITY_MEDIUM, hw::MSG_ESC_THR_READY_CONTROL, hw::SRC_NODE_ID);
    send_ext_frame(fd, id, {uint8_t(enable ? 0xAA : 0x55), hw::tail_byte(tid++)});
}

void send_select_can(int fd, uint8_t& tid, uint8_t esc_id) {
    uint32_t id = hw::service_request_id(hw::PRIORITY_MEDIUM, hw::SRV_THROTTLE_SELECT, esc_id, hw::SRC_NODE_ID);
    send_ext_frame(fd, id, {0x00, hw::tail_byte(tid++)});
}

void send_raw_once(int fd, uint8_t& tid, uint16_t ch0, uint16_t ch1, uint16_t ch2, uint16_t ch3) {
    uint32_t id = hw::message_id(hw::PRIORITY_HIGHEST, hw::MSG_RAW_COMMAND, hw::SRC_NODE_ID);
    auto payload = hw::pack4_throttle(ch0, ch1, ch2, ch3);
    payload.push_back(hw::tail_byte(tid++));
    send_ext_frame(fd, id, payload);
}

void send_set_baud(int fd, uint8_t& tid, uint8_t esc_id, uint8_t baud_rate) {
    uint32_t id = hw::service_request_id(
        hw::PRIORITY_MEDIUM,
        hw::SRV_SET_BAUD,
        esc_id,
        hw::SRC_NODE_ID
    );
    send_ext_frame(fd, id, {baud_rate, hw::tail_byte(tid++)});

    const char* baud_names[] = {
    "1M",
    "500K",
    "250K",
    "200K",
    "100K",
    "50K"
    };
    std::cout << "Sent Set Baud to ESC 0x" << std::hex << int(esc_id) << std::dec
              << " -> " << baud_names[baud_rate] << "\n";
    std::cout << "IMPORTANT: Power cycle (disconnect/reconnect power) ESC for change to take effect!\n";
}

// 打印当前四通道油门
void print_now(const hw::ThrottleRamp& ramp, const char* tag) {
    std::cout << tag << " " << ramp.now[0] << " " << ramp.now[1] << " "
              << ramp.now[2] << " " << ramp.now[3] << "\n";
}

// 连续发送零油门帧，确保电调确认回到零
void send_zero_frames(int fd, uint8_t& tid, int count) {
    for (int i = 0; i < count; ++i) {
        send_raw_once(fd, tid, 0, 0, 0, 0);
        std::this_thread::sleep_for(std::chrono::milliseconds(hw::CONTROL_PERIOD_MS));
    }
}

// 按斜率把当前油门降到零
void ramp_down(int fd, uint8_t& tid, hw::ThrottleRamp& ramp) {
    if (ramp.at_zero()) return;

    std::cout << "Ramping down to zero throttle...\n";
    ramp.goal_zero();
    while (!ramp.settled()) {
        if (ramp.tick(hw::CONTROL_PERIOD_MS)) print_now(ramp, "当前油门");
        send_raw_once(fd, tid, ramp.now[0], ramp.now[1], ramp.now[2], ramp.now[3]);
        std::this_thread::sleep_for(std::chrono::milliseconds(hw::CONTROL_PERIOD_MS));
    }
    std::cout << "油门到位 0 0 0 0\n";
}

// 依次设置 CAN 油门源、使能油门、零油门等待
void prepare_throttle(int fd, uint8_t& tid, const std::vector<uint8_t>& esc_ids) {
    std::cout << "Select CAN throttle source...\n";
    for (uint8_t esc_id : esc_ids) {
        send_select_can(fd, tid, esc_id);
        std::cout << "Selected ESC 0x" << std::hex << int(esc_id) << std::dec << "\n";
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }

    std::cout << "Enable throttle...\n";
    send_ready(fd, tid, true);
    std::this_thread::sleep_for(std::chrono::milliseconds(100));

    std::cout << "Sending zero throttle for 2 seconds...\n";
    for (int i = 0; i < 100 && running; ++i) {
        send_raw_once(fd, tid, 0, 0, 0, 0);
        std::this_thread::sleep_for(std::chrono::milliseconds(hw::CONTROL_PERIOD_MS));
    }
}

void usage(const char* argv0) {
    std::cerr
        << "用法:\n"
        << "  " << argv0 << " can0 --get-id\n"
        << "      查询电调当前 CAN 节点 ID 和油门通道\n\n"
        << "  " << argv0 << " can0 --ready\n"
        << "      发送油门使能命令，对应 ESCThrReadyControl = 0xAA\n\n"
        << "  " << argv0 << " can0 --disable-ready\n"
        << "      发送油门失能命令，对应 ESCThrReadyControl = 0x55\n\n"
        << "  " << argv0 << " can0 --select-can ESC_ID\n"
        << "      将指定电调切换为 CAN 数字油门模式，ESC_ID 例如 0x01 或 0x7D\n\n"
        << "  " << argv0 << " can0 --set-id OLD_ID NEW_ID CHANNEL\n"
        << "      修改电调节点 ID 和油门通道；建议总线上只接一个电调时使用\n"
        << "      例如: " << argv0 << " can0 --set-id 0x7D 0x01 1\n\n"
        << "  " << argv0 << " can0 --zero\n"
        << "      持续发送零油门，用于让电调进入有效零油门/待命状态；按 Ctrl+C 停止\n\n"
        << "  " << argv0 << " can0 --throttle CH1 CH2 CH3 CH4\n"
        << "      持续发送四通道油门，范围 0~8191；缓起，Ctrl+C 后缓停\n"
        << "      例如: " << argv0 << " can0 --throttle 1000 1000 1000 1000\n\n"
        << "  " << argv0 << " can0 --run ESC_ID CH1 CH2 CH3 CH4\n"
        << "      一条命令完成 CAN 油门选择、油门使能、零油门等待、缓起到目标油门\n"
        << "      例如: " << argv0 << " can0 --run 0x01 1000 1000 1000 1000\n\n"
        << "  " << argv0 << " can0 --live ESC_ID1 [ESC_ID2 ESC_ID3 ESC_ID4]\n"
        << "      Select CAN throttle source for 1~4 ESCs, then input CH1 CH2 CH3 CH4\n"
        << "      输入 stop 时按斜率缓降到零后退出；Ctrl+C 同样缓停\n\n"
        << "  " << argv0 << " can0 --set-baud ESC_ID BAUD\n"
        << "      设置电调 CAN 波特率 (需要断电重启生效)\n"
        << "      BAUD: 0=1M, 1=500K, 2=250K, 3=200K, 4=100K, 5=50K\n"
        << "      例如: " << argv0 << " can0 --set-baud 0x01 0\n\n"
        << "  " << argv0 << " --self-test-pack\n"
        << "      自检油门打包格式是否正确；1000 四通道应输出 E8 0F A0 3E 80 FA 03\n"
        << "  " << argv0 << " --self-test-ramp\n"
        << "      不接触 CAN，只按当前参数推演 0→2000→0 的斜坡用时\n\n"
        << "缓起缓停参数：hobbywing_can.cpp 中 hw::RAMP_STEP / hw::RAMP_PERIOD_MS，\n"
        << "      默认每 " << hw::RAMP_PERIOD_MS << "ms 调整 " << hw::RAMP_STEP
        << " 油门，即 0 到 2000 需要 1 秒；hw::RAMP_ENABLE=false 可关闭斜坡。\n";
}

int main(int argc, char** argv) {
    std::signal(SIGINT, on_signal);
    std::signal(SIGTERM, on_signal);
    std::signal(SIGHUP, on_signal);

    if (argc == 2 && std::string(argv[1]) == "--self-test-pack") {
        auto p = hw::pack4_throttle(1000, 1000, 1000, 1000);
        std::cout << "pack(1000,1000,1000,1000) = ";
        for (uint8_t b : p) std::printf("%02X ", b);
        std::cout << "\nExpected: E8 0F A0 3E 80 FA 03\n";
        return 0;
    }

    // 不接触 CAN，只按当前斜坡参数推演 0→2000→0 的时间
    if (argc == 2 && std::string(argv[1]) == "--self-test-ramp") {
        hw::ThrottleRamp ramp;
        ramp.set_goal(2000, 2000, 0, 0);

        int up_ms = 0;
        while (!ramp.settled()) {
            ramp.tick(hw::CONTROL_PERIOD_MS);
            up_ms += hw::CONTROL_PERIOD_MS;
        }
        std::cout << "0 -> 2000 用时 " << up_ms << " ms\n";

        ramp.goal_zero();
        int down_ms = 0;
        while (!ramp.settled()) {
            ramp.tick(hw::CONTROL_PERIOD_MS);
            down_ms += hw::CONTROL_PERIOD_MS;
        }
        std::cout << "2000 -> 0 用时 " << down_ms << " ms\n";
        std::cout << "斜坡参数：RAMP_ENABLE=" << (hw::RAMP_ENABLE ? "true" : "false")
                  << " RAMP_STEP=" << hw::RAMP_STEP
                  << " RAMP_PERIOD_MS=" << hw::RAMP_PERIOD_MS << "\n";
        return 0;
    }

    if (argc < 3) {
        usage(argv[0]);
        return 2;
    }

    const std::string ifname = argv[1];
    const std::string mode = argv[2];

    try {
        int fd = open_can(ifname);
        uint8_t tid = 0;

        if (mode == "--get-id") {
            uint32_t id = hw::message_id(hw::PRIORITY_MEDIUM, hw::MSG_GET_ESC_ID, hw::SRC_NODE_ID);
            send_ext_frame(fd, id, {0x00, hw::tail_byte(tid++)});
            std::cout << "Sent get ESC ID\n";

        } else if (mode == "--ready" || mode == "--disable-ready") {
            send_ready(fd, tid, mode == "--ready");
            std::cout << "Sent throttle " << (mode == "--ready" ? "enable" : "disable") << "\n";

        } else if (mode == "--select-can") {
            if (argc != 4) { usage(argv[0]); return 2; }
            uint8_t esc_id = parse_node_id(argv[3]);
            send_select_can(fd, tid, esc_id);
            std::cout << "Sent ThrottleSelect CAN to ESC 0x" << std::hex << int(esc_id) << std::dec << "\n";

        } else if (mode == "--set-id") {
            if (argc != 6) { usage(argv[0]); return 2; }

            uint8_t old_id = parse_node_id(argv[3]);
            uint8_t new_id = parse_node_id(argv[4]);
            int channel_i = std::stoi(argv[5], nullptr, 0);
            if (channel_i < 1 || channel_i > 8) throw std::runtime_error("CHANNEL must be 1..8");

            uint32_t id = hw::service_request_id(hw::PRIORITY_MEDIUM, hw::SRV_SET_ID, old_id, hw::SRC_NODE_ID);
            send_ext_frame(fd, id, {new_id, uint8_t(channel_i), hw::tail_byte(tid++)});

            std::cout << "Sent SetID old=0x" << std::hex << int(old_id)
                      << " new=0x" << int(new_id) << std::dec
                      << " channel=" << channel_i << "\n";

        } else if (mode == "--set-baud") {
            if (argc != 5) { usage(argv[0]); return 2; }

            uint8_t esc_id = parse_node_id(argv[3]);
            uint8_t baud = parse_baud(argv[4]);

            send_set_baud(fd, tid, esc_id, baud);

        } else if (mode == "--zero" || mode == "--throttle") {
            hw::ThrottleRamp ramp;

            if (mode == "--throttle") {
                if (argc != 7) { usage(argv[0]); return 2; }
                ramp.set_goal(parse_throttle(argv[3]), parse_throttle(argv[4]),
                              parse_throttle(argv[5]), parse_throttle(argv[6]));
            }

            std::cout << "Sending RawCommand at 50Hz. Press Ctrl+C to stop.\n";
            while (running) {
                if (ramp.tick(hw::CONTROL_PERIOD_MS)) print_now(ramp, "当前油门");
                send_raw_once(fd, tid, ramp.now[0], ramp.now[1], ramp.now[2], ramp.now[3]);
                std::this_thread::sleep_for(std::chrono::milliseconds(hw::CONTROL_PERIOD_MS));
            }

            ramp_down(fd, tid, ramp);
            send_raw_once(fd, tid, 0, 0, 0, 0);
            std::cout << "Stopped and sent zero throttle\n";

        } else if (mode == "--run") {
            if (argc != 8) { usage(argv[0]); return 2; }

            uint8_t esc_id = parse_node_id(argv[3]);
            hw::ThrottleRamp ramp;
            const uint16_t goal[4] = {
                parse_throttle(argv[4]),
                parse_throttle(argv[5]),
                parse_throttle(argv[6]),
                parse_throttle(argv[7]),
            };

            prepare_throttle(fd, tid, {esc_id});
            ramp.set_goal(goal[0], goal[1], goal[2], goal[3]);
            std::cout << "Ramping up to target throttle at 50Hz. Press Ctrl+C to stop.\n";
            std::cout << "目标油门 " << goal[0] << " " << goal[1] << " "
                      << goal[2] << " " << goal[3] << "\n";

            while (running) {
                if (ramp.tick(hw::CONTROL_PERIOD_MS)) print_now(ramp, "当前油门");
                send_raw_once(fd, tid, ramp.now[0], ramp.now[1], ramp.now[2], ramp.now[3]);
                std::this_thread::sleep_for(std::chrono::milliseconds(hw::CONTROL_PERIOD_MS));
            }
            if (ramp.settled()) {
                std::cout << "油门到位 " << ramp.now[0] << " " << ramp.now[1] << " "
                          << ramp.now[2] << " " << ramp.now[3] << "\n";
            }

            std::cout << "Stopping...\n";
            ramp_down(fd, tid, ramp);
            send_zero_frames(fd, tid, 20);
            send_ready(fd, tid, false);
            std::cout << "Stopped, sent zero throttle and disabled throttle\n";

        } else if (mode == "--live") {
            if (argc < 4 || argc > 7) { usage(argv[0]); return 2; }

            std::vector<uint8_t> esc_ids;
            for (int i = 3; i < argc; ++i) {
                esc_ids.push_back(parse_node_id(argv[i]));
            }
            hw::ThrottleRamp ramp;

            prepare_throttle(fd, tid, esc_ids);

            std::cout << "Input throttle as: CH1 CH2 CH3 CH4, range 0..8191. "
                         "Input stop to ramp down and quit, Ctrl+C to stop.\n";
            bool quit = false;
            while (running && !quit) {
                if (stdin_line_ready()) {
                    std::string line;
                    std::getline(std::cin, line);

                    std::istringstream iss(line);
                    int v0 = 0, v1 = 0, v2 = 0, v3 = 0;
                    if (iss >> v0 >> v1 >> v2 >> v3) {
                        if (v0 >= 0 && v0 <= 8191 &&
                            v1 >= 0 && v1 <= 8191 &&
                            v2 >= 0 && v2 <= 8191 &&
                            v3 >= 0 && v3 <= 8191) {
                            ramp.set_goal(uint16_t(v0), uint16_t(v1), uint16_t(v2), uint16_t(v3));
                            std::cout << "目标油门 " << v0 << " " << v1 << " " << v2 << " " << v3 << "\n";
                        } else {
                            std::cout << "Ignored: throttle must be 0..8191\n";
                        }
                    } else if (line == "stop" || line == "s" ||
                               line == "quit" || line == "q" || line == "exit") {
                        quit = true;
                    } else if (!line.empty()) {
                        std::cout << "Ignored: input 4 numbers or stop\n";
                    }
                }

                if (ramp.tick(hw::CONTROL_PERIOD_MS)) print_now(ramp, "当前油门");
                send_raw_once(fd, tid, ramp.now[0], ramp.now[1], ramp.now[2], ramp.now[3]);
                std::this_thread::sleep_for(std::chrono::milliseconds(hw::CONTROL_PERIOD_MS));
            }

            std::cout << "Stopping...\n";
            ramp_down(fd, tid, ramp);
            send_zero_frames(fd, tid, 20);
            send_ready(fd, tid, false);
            std::cout << "Stopped, sent zero throttle and disabled throttle\n";

        } else {
            usage(argv[0]);
            return 2;
        }

        close(fd);
    } catch (const std::exception& e) {
        std::cerr << "Error: " << e.what() << "\n";
        return 1;
    }

    return 0;
}
