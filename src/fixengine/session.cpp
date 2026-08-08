#include "session.h"

#include <algorithm>
#include <arpa/inet.h>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

namespace fixengine {

namespace {

constexpr char SOH = '\x01';
const std::string kBeginStringField = std::string("8=FIX.4.2") + SOH;

std::string format_num(double v) {
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%.4f", v);
    std::string s(buf);
    size_t last_non_zero = s.find_last_not_of('0');
    if (last_non_zero != std::string::npos) {
        s.erase(s[last_non_zero] == '.' ? last_non_zero : last_non_zero + 1);
    }
    return s;
}

std::string errno_message(const std::string &what) {
    return what + ": " + std::strerror(errno);
}

}  // namespace

FixSession::FixSession(Role role, std::string sender_comp_id, std::string target_comp_id,
                        int heartbeat_interval_sec)
    : role_(role),
      sender_comp_id_(std::move(sender_comp_id)),
      target_comp_id_(std::move(target_comp_id)),
      heartbeat_interval_(heartbeat_interval_sec) {}

FixSession::~FixSession() {
    // Never join here: this destructor may run while the caller (e.g.
    // Python's garbage collector) holds the GIL, and the background thread
    // may be blocked trying to acquire that same GIL to invoke a callback.
    // Joining would deadlock; detaching lets it finish and exit on its own
    // once the (now-closed) socket unblocks it. Call close() explicitly
    // for a synchronous, deadlock-free shutdown.
    close_socket();
    if (io_thread_.joinable()) {
        io_thread_.detach();
    }
}

void FixSession::close() {
    // Setting state_ alone isn't enough: once close_socket() below sets
    // fd_ to -1, poll() on an fd of -1 just times out forever without
    // ever reporting an error, so run_io_loop would spin indefinitely
    // instead of noticing the socket is gone. stop_requested_ gives it an
    // explicit, unambiguous signal to exit on its next iteration.
    stop_requested_ = true;
    close_socket();
    if (io_thread_.joinable()) {
        io_thread_.join();
    }
}

void FixSession::close_socket() {
    std::lock_guard<std::mutex> lock(socket_mutex_);
    if (fd_ >= 0) {
        // shutdown() reliably wakes a concurrent poll()/recv() blocked on
        // this fd in the background thread; close() alone races with it
        // (the fd number can even be reused before the blocked call
        // returns), which can hang close()'s subsequent thread join.
        ::shutdown(fd_, SHUT_RDWR);
        ::close(fd_);
        fd_ = -1;
    }
    if (listen_fd_ >= 0) {
        ::close(listen_fd_);
        listen_fd_ = -1;
    }
}

void FixSession::connect(const std::string &host, uint16_t port) {
    fd_ = ::socket(AF_INET, SOCK_STREAM, 0);
    if (fd_ < 0) throw FixSessionError(errno_message("socket() failed"));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    if (::inet_pton(AF_INET, host.c_str(), &addr.sin_addr) != 1) {
        throw FixSessionError("invalid host address: " + host);
    }
    if (::connect(fd_, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) != 0) {
        throw FixSessionError(errno_message("connect() failed"));
    }

    state_ = State::AwaitingLogon;
    last_sent_ = last_received_ = std::chrono::steady_clock::now();

    FixMessage logon;
    logon.set(98, "0");
    logon.set(108, std::to_string(heartbeat_interval_.count()));
    send_message("A", logon);

    FixMessage reply = read_one_message_blocking();
    if (reply.msg_type() != "A") {
        throw FixSessionError("expected Logon (A) during handshake, got MsgType=" + reply.msg_type());
    }
    if (reply.msg_seq_num() != expected_incoming_seq_) {
        throw FixSessionError("sequence gap during Logon handshake");
    }
    expected_incoming_seq_++;
    last_received_ = std::chrono::steady_clock::now();
    state_ = State::Active;
    if (on_logon_) on_logon_();

    io_thread_ = std::thread(&FixSession::run_io_loop, this);
}

void FixSession::accept(uint16_t port) {
    listen_fd_ = ::socket(AF_INET, SOCK_STREAM, 0);
    if (listen_fd_ < 0) throw FixSessionError(errno_message("socket() failed"));

    int opt = 1;
    ::setsockopt(listen_fd_, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = INADDR_ANY;
    addr.sin_port = htons(port);
    if (::bind(listen_fd_, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) != 0) {
        throw FixSessionError(errno_message("bind() failed"));
    }
    if (::listen(listen_fd_, 1) != 0) {
        throw FixSessionError(errno_message("listen() failed"));
    }

    fd_ = ::accept(listen_fd_, nullptr, nullptr);
    if (fd_ < 0) throw FixSessionError(errno_message("accept() failed"));
    ::close(listen_fd_);
    listen_fd_ = -1;

    state_ = State::AwaitingLogon;
    last_sent_ = last_received_ = std::chrono::steady_clock::now();

    FixMessage request = read_one_message_blocking();
    if (request.msg_type() != "A") {
        throw FixSessionError("expected Logon (A) during handshake, got MsgType=" + request.msg_type());
    }
    if (request.msg_seq_num() != expected_incoming_seq_) {
        throw FixSessionError("sequence gap during Logon handshake");
    }
    expected_incoming_seq_++;
    last_received_ = std::chrono::steady_clock::now();

    FixMessage logon;
    logon.set(98, "0");
    logon.set(108, std::to_string(heartbeat_interval_.count()));
    send_message("A", logon);

    state_ = State::Active;
    if (on_logon_) on_logon_();

    io_thread_ = std::thread(&FixSession::run_io_loop, this);
}

std::optional<std::string> FixSession::try_extract_message() {
    if (recv_buffer_.size() < kBeginStringField.size()) return std::nullopt;
    if (recv_buffer_.compare(0, kBeginStringField.size(), kBeginStringField) != 0) {
        throw FixSessionError("out-of-sync byte stream: expected BeginString");
    }
    size_t soh2 = recv_buffer_.find(SOH, kBeginStringField.size());
    if (soh2 == std::string::npos) return std::nullopt;
    if (recv_buffer_.compare(kBeginStringField.size(), 2, "9=") != 0) {
        throw FixSessionError("malformed BodyLength field");
    }
    size_t len_start = kBeginStringField.size() + 2;
    int body_len = std::stoi(recv_buffer_.substr(len_start, soh2 - len_start));

    // "10=" + exactly 3 checksum digits + SOH, always 7 bytes.
    size_t total_len = soh2 + 1 + static_cast<size_t>(body_len) + 7;
    if (recv_buffer_.size() < total_len) return std::nullopt;

    std::string raw = recv_buffer_.substr(0, total_len);
    recv_buffer_.erase(0, total_len);
    return raw;
}

FixMessage FixSession::read_one_message_blocking() {
    while (true) {
        auto extracted = try_extract_message();
        if (extracted) {
            log_raw("RECV", *extracted);
            return FixMessage::parse(*extracted);
        }

        char buf[4096];
        ssize_t n = ::recv(fd_, buf, sizeof(buf), 0);
        if (n <= 0) {
            throw FixSessionError(n == 0 ? "peer closed connection during handshake"
                                          : errno_message("recv() failed"));
        }
        recv_buffer_.append(buf, static_cast<size_t>(n));
    }
}

void FixSession::log_raw(const std::string &direction, const std::string &raw) {
    if (on_raw_message_) on_raw_message_(direction, raw);
}

void FixSession::send_message(const std::string &msg_type, const FixMessage &msg) {
    std::lock_guard<std::mutex> lock(send_mutex_);
    int seq = next_outgoing_seq_++;
    std::string raw = msg.encode(msg_type, sender_comp_id_, target_comp_id_, seq,
                                  std::chrono::system_clock::now());
    const char *p = raw.data();
    size_t remaining = raw.size();
    while (remaining > 0) {
        ssize_t n = ::send(fd_, p, remaining, 0);
        if (n <= 0) {
            throw FixSessionError(errno_message("send() failed"));
        }
        p += n;
        remaining -= static_cast<size_t>(n);
    }
    last_sent_ = std::chrono::steady_clock::now();
    log_raw("SENT", raw);
}

void FixSession::send_heartbeat(const std::string &test_req_id) {
    FixMessage msg;
    if (!test_req_id.empty()) msg.set(112, test_req_id);
    send_message("0", msg);
}

void FixSession::send_test_request() {
    std::string id = std::to_string(++test_req_id_counter_);
    FixMessage msg;
    msg.set(112, id);
    send_message("1", msg);
    test_request_pending_ = true;
    test_request_sent_ = std::chrono::steady_clock::now();
}

void FixSession::fail(const std::string &reason) {
    state_ = State::Disconnected;
    if (on_session_error_) on_session_error_(reason);
}

void FixSession::send_new_order_single(const NewOrderSingle &order) {
    if (state_.load() != State::Active) {
        throw FixSessionError("cannot send NewOrderSingle: session is not active");
    }
    FixMessage msg;
    msg.set(11, order.cl_ord_id);
    msg.set(55, order.symbol);
    msg.set(54, std::string(1, order.side));
    msg.set(38, format_num(order.order_qty));
    msg.set(40, std::string(1, order.ord_type));
    if (order.ord_type == '2') {
        msg.set(44, format_num(order.price));
    }
    send_message("D", msg);
}

void FixSession::send_execution_report(const ExecutionReport &report) {
    if (state_.load() != State::Active) {
        throw FixSessionError("cannot send ExecutionReport: session is not active");
    }
    FixMessage msg;
    msg.set(37, report.order_id);
    msg.set(11, report.cl_ord_id);
    msg.set(17, report.exec_id);
    msg.set(150, std::string(1, report.exec_type));
    msg.set(39, std::string(1, report.ord_status));
    msg.set(55, report.symbol);
    msg.set(54, std::string(1, report.side));
    msg.set(32, format_num(report.last_shares));
    msg.set(31, format_num(report.last_px));
    msg.set(151, format_num(report.leaves_qty));
    msg.set(14, format_num(report.cum_qty));
    msg.set(6, format_num(report.avg_px));
    send_message("8", msg);
}

void FixSession::logout(const std::string &text) {
    if (state_.load() != State::Active) {
        throw FixSessionError("cannot logout: session is not active");
    }
    FixMessage msg;
    if (!text.empty()) msg.set(58, text);
    state_ = State::AwaitingLogoutAck;
    send_message("5", msg);
}

bool FixSession::handle_message(const FixMessage &msg) {
    int seq = msg.msg_seq_num();
    if (seq != expected_incoming_seq_) {
        fail("sequence gap: expected " + std::to_string(expected_incoming_seq_) + " got " +
             std::to_string(seq));
        return false;
    }
    expected_incoming_seq_++;
    last_received_ = std::chrono::steady_clock::now();
    test_request_pending_ = false;

    const std::string type = msg.msg_type();

    if (type == "0") {
        return true;
    }
    if (type == "1") {
        send_heartbeat(msg.has(112) ? msg.get(112) : "");
        return true;
    }
    if (type == "5") {
        bool we_initiated_logout = (state_.load() == State::AwaitingLogoutAck);
        if (!we_initiated_logout) {
            FixMessage ack;
            send_message("5", ack);
        }
        state_ = State::LoggedOut;
        if (on_logout_) on_logout_();
        return false;
    }
    if (type == "D") {
        NewOrderSingle order;
        order.cl_ord_id = msg.get(11);
        order.symbol = msg.get(55);
        order.side = msg.get(54).at(0);
        order.order_qty = std::stod(msg.get(38));
        order.ord_type = msg.get(40).at(0);
        order.price = msg.has(44) ? std::stod(msg.get(44)) : 0.0;
        if (on_new_order_single_) on_new_order_single_(order);
        return true;
    }
    if (type == "8") {
        ExecutionReport report;
        report.order_id = msg.get(37);
        report.cl_ord_id = msg.get(11);
        report.exec_id = msg.get(17);
        report.exec_type = msg.get(150).at(0);
        report.ord_status = msg.get(39).at(0);
        report.symbol = msg.get(55);
        report.side = msg.get(54).at(0);
        report.last_shares = msg.has(32) ? std::stod(msg.get(32)) : 0.0;
        report.last_px = msg.has(31) ? std::stod(msg.get(31)) : 0.0;
        report.leaves_qty = msg.has(151) ? std::stod(msg.get(151)) : 0.0;
        report.cum_qty = msg.has(14) ? std::stod(msg.get(14)) : 0.0;
        report.avg_px = msg.has(6) ? std::stod(msg.get(6)) : 0.0;
        if (on_execution_report_) on_execution_report_(report);
        return true;
    }

    fail("unsupported MsgType: " + type);
    return false;
}

void FixSession::run_io_loop() {
    while (true) {
        State s = state_.load();
        if (s == State::Disconnected || s == State::LoggedOut || stop_requested_.load()) break;

        pollfd pfd{fd_, POLLIN, 0};
        int timeout_ms = static_cast<int>(
            std::min<long long>(1000, heartbeat_interval_.count() * 500));
        int rv = ::poll(&pfd, 1, timeout_ms);

        if (rv < 0) {
            if (errno == EINTR) continue;
            fail(errno_message("poll() failed"));
            break;
        }

        if (rv > 0 && (pfd.revents & (POLLIN | POLLHUP | POLLERR))) {
            char buf[4096];
            ssize_t n = ::recv(fd_, buf, sizeof(buf), 0);
            if (n <= 0) {
                fail(n == 0 ? "peer closed connection" : errno_message("recv() failed"));
                break;
            }
            recv_buffer_.append(buf, static_cast<size_t>(n));

            bool stop = false;
            while (true) {
                std::optional<std::string> raw;
                try {
                    raw = try_extract_message();
                } catch (const FixSessionError &e) {
                    fail(e.what());
                    stop = true;
                    break;
                }
                if (!raw) break;
                log_raw("RECV", *raw);

                FixMessage msg;
                try {
                    msg = FixMessage::parse(*raw);
                } catch (const FixSessionError &e) {
                    fail(e.what());
                    stop = true;
                    break;
                }
                if (!handle_message(msg)) {
                    stop = true;
                    break;
                }
            }
            if (stop) break;
        }

        auto now = std::chrono::steady_clock::now();
        if (now - last_sent_ >= heartbeat_interval_) {
            send_heartbeat();
        }
        if (!test_request_pending_ &&
            (now - last_received_) >= heartbeat_interval_ + heartbeat_interval_ / 2) {
            send_test_request();
        } else if (test_request_pending_ && (now - test_request_sent_) >= heartbeat_interval_) {
            fail("heartbeat timeout: no response to TestRequest");
            break;
        }
    }
    close_socket();
}

}  // namespace fixengine
