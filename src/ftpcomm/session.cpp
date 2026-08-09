#include "session.h"

#include <arpa/inet.h>
#include <cctype>
#include <cerrno>
#include <cstring>
#include <fstream>
#include <netinet/in.h>
#include <sstream>
#include <sys/socket.h>
#include <unistd.h>
#include <vector>

#include "sandbox.h"

namespace FtpCommEngine {

namespace fs = std::filesystem;

namespace {

void write_all(int fd, const std::string &data) {
    const char *p = data.data();
    size_t remaining = data.size();
    while (remaining > 0) {
        ssize_t n = ::send(fd, p, remaining, 0);
        if (n <= 0) throw std::runtime_error("send() failed during data transfer");
        p += n;
        remaining -= static_cast<size_t>(n);
    }
}

std::string to_upper(const std::string &s) {
    std::string out = s;
    for (auto &c : out) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    return out;
}

}  // namespace

FtpSession::FtpSession(FtpServer &server, int control_fd) : server_(server), control_fd_(control_fd) {}

FtpSession::~FtpSession() {
    close_control();
    close_data_listener();
}

void FtpSession::close_control() {
    std::lock_guard<std::mutex> lock(socket_mutex_);
    int fd = control_fd_.load();
    if (fd >= 0) {
        ::shutdown(fd, SHUT_RDWR);
        ::close(fd);
        control_fd_ = -1;
    }
}

void FtpSession::close_data_listener() {
    std::lock_guard<std::mutex> lock(socket_mutex_);
    int fd = data_listen_fd_.load();
    if (fd >= 0) {
        ::shutdown(fd, SHUT_RDWR);
        ::close(fd);
        data_listen_fd_ = -1;
    }
}

void FtpSession::request_stop() {
    stop_requested_ = true;
    close_control();
    close_data_listener();
}

void FtpSession::send_reply(int code, const std::string &text) {
    std::string line = std::to_string(code) + " " + text + "\r\n";
    int fd = control_fd_.load();
    if (fd < 0) return;
    const char *p = line.data();
    size_t remaining = line.size();
    while (remaining > 0) {
        ssize_t n = ::send(fd, p, remaining, 0);
        if (n <= 0) return;
        p += n;
        remaining -= static_cast<size_t>(n);
    }
}

int FtpSession::open_data_connection() {
    if (pasv_pending_) {
        int listen_fd = data_listen_fd_.load();
        pasv_pending_ = false;
        int fd = ::accept(listen_fd, nullptr, nullptr);
        close_data_listener();
        if (fd < 0) {
            throw std::runtime_error("failed to accept PASV data connection");
        }
        return fd;
    }
    if (active_pending_) {
        active_pending_ = false;
        int fd = ::socket(AF_INET, SOCK_STREAM, 0);
        if (fd < 0) throw std::runtime_error("socket() failed for active-mode data connection");

        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_port = htons(static_cast<uint16_t>(active_port_));
        if (::inet_pton(AF_INET, active_host_.c_str(), &addr.sin_addr) != 1 ||
            ::connect(fd, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) != 0) {
            ::close(fd);
            throw std::runtime_error("failed to connect active-mode data connection");
        }
        return fd;
    }
    throw std::runtime_error("no data connection mode configured (send PASV or PORT first)");
}

void FtpSession::run() {
    send_reply(220, "FtpCommEngine ready");

    std::string buffer;
    char chunk[4096];
    while (!stop_requested_.load()) {
        size_t newline = buffer.find('\n');
        if (newline == std::string::npos) {
            int fd = control_fd_.load();
            if (fd < 0) break;
            ssize_t n = ::recv(fd, chunk, sizeof(chunk), 0);
            if (n <= 0) break;
            buffer.append(chunk, static_cast<size_t>(n));
            continue;
        }
        std::string line = buffer.substr(0, newline);
        buffer.erase(0, newline + 1);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty()) continue;

        if (!handle_command(line)) break;
    }

    close_control();
    close_data_listener();
    finished_ = true;
}

bool FtpSession::handle_command(const std::string &line) {
    size_t sp = line.find(' ');
    std::string verb = to_upper(sp == std::string::npos ? line : line.substr(0, sp));
    std::string arg = sp == std::string::npos ? "" : line.substr(sp + 1);

    if (verb == "USER") return cmd_user(arg);
    if (verb == "PASS") return cmd_pass(arg);
    if (verb == "SYST") return cmd_syst();
    if (verb == "TYPE") return cmd_type(arg);
    if (verb == "PASV") return cmd_pasv();
    if (verb == "PORT") return cmd_port(arg);
    if (verb == "LIST") return cmd_list(arg);
    if (verb == "STOR") return cmd_stor(arg);
    if (verb == "RETR") return cmd_retr(arg);
    if (verb == "QUIT") return cmd_quit();

    send_reply(502, "Command not implemented: " + verb);
    return true;
}

bool FtpSession::cmd_user(const std::string &arg) {
    if (arg.empty()) {
        send_reply(501, "USER requires a username");
        return true;
    }
    if (!server_.user_exists(arg)) {
        send_reply(530, "Not logged in");
        return true;
    }
    pending_username_ = arg;
    send_reply(331, "Password required for " + arg);
    return true;
}

bool FtpSession::cmd_pass(const std::string &arg) {
    if (pending_username_.empty()) {
        send_reply(503, "Login with USER first");
        return true;
    }
    if (!server_.authenticate(pending_username_, arg)) {
        send_reply(530, "Login incorrect");
        pending_username_.clear();
        return true;
    }

    username_ = pending_username_;
    pending_username_.clear();
    try {
        inbound_root_ = server_.inbound_root(username_);
        outbound_root_ = server_.outbound_root(username_);
    } catch (const std::exception &e) {
        send_reply(451, "Internal error resolving storage paths");
        server_.notify_error(std::string("session error: ") + e.what());
        username_.clear();
        return true;
    }
    authenticated_ = true;
    send_reply(230, "Logged in");
    return true;
}

bool FtpSession::cmd_syst() {
    send_reply(215, "UNIX Type: L8");
    return true;
}

bool FtpSession::cmd_type(const std::string &arg) {
    std::string t = to_upper(arg);
    if (t == "A" || t == "I") {
        send_reply(200, "Type set to " + t);
    } else {
        send_reply(504, "Type not supported: " + arg);
    }
    return true;
}

bool FtpSession::cmd_pasv() {
    if (!authenticated_) {
        send_reply(530, "Not logged in");
        return true;
    }
    close_data_listener();
    active_pending_ = false;

    try {
        auto [fd, port] = server_.allocate_pasv_listener();
        data_listen_fd_ = fd;
        pasv_pending_ = true;

        sockaddr_in local_addr{};
        socklen_t len = sizeof(local_addr);
        ::getsockname(control_fd_.load(), reinterpret_cast<sockaddr *>(&local_addr), &len);
        auto *ip_bytes = reinterpret_cast<unsigned char *>(&local_addr.sin_addr);

        int p1 = (port >> 8) & 0xFF;
        int p2 = port & 0xFF;
        std::ostringstream oss;
        oss << "Entering Passive Mode (" << static_cast<int>(ip_bytes[0]) << ","
            << static_cast<int>(ip_bytes[1]) << "," << static_cast<int>(ip_bytes[2]) << ","
            << static_cast<int>(ip_bytes[3]) << "," << p1 << "," << p2 << ")";
        send_reply(227, oss.str());
    } catch (const std::exception &e) {
        send_reply(425, std::string("Cannot open passive connection: ") + e.what());
    }
    return true;
}

bool FtpSession::cmd_port(const std::string &arg) {
    if (!authenticated_) {
        send_reply(530, "Not logged in");
        return true;
    }
    std::vector<int> parts;
    std::stringstream ss(arg);
    std::string token;
    bool ok = true;
    while (std::getline(ss, token, ',')) {
        try {
            parts.push_back(std::stoi(token));
        } catch (...) {
            ok = false;
            break;
        }
    }
    if (!ok || parts.size() != 6) {
        send_reply(501, "Malformed PORT command");
        return true;
    }
    for (int v : parts) {
        if (v < 0 || v > 255) {
            send_reply(501, "Malformed PORT command");
            return true;
        }
    }

    std::ostringstream host_oss;
    host_oss << parts[0] << "." << parts[1] << "." << parts[2] << "." << parts[3];
    active_host_ = host_oss.str();
    active_port_ = (parts[4] << 8) | parts[5];
    active_pending_ = true;
    pasv_pending_ = false;
    close_data_listener();

    send_reply(200, "PORT command successful");
    return true;
}

bool FtpSession::cmd_list(const std::string &arg) {
    if (!authenticated_) {
        send_reply(530, "Not logged in");
        return true;
    }
    fs::path dir;
    try {
        dir = resolve_and_check(outbound_root_, arg.empty() ? "." : arg);
    } catch (const FtpSandboxViolation &e) {
        send_reply(550, std::string("Permission denied: ") + e.what());
        return true;
    }

    int data_fd;
    try {
        send_reply(150, "Opening data connection for directory listing");
        data_fd = open_data_connection();
    } catch (const std::exception &e) {
        send_reply(425, std::string("Cannot open data connection: ") + e.what());
        return true;
    }

    std::ostringstream listing;
    std::error_code ec;
    if (fs::is_directory(dir, ec)) {
        for (auto &entry : fs::directory_iterator(dir, ec)) {
            bool is_dir = entry.is_directory(ec);
            uintmax_t size = (!is_dir && entry.is_regular_file(ec)) ? entry.file_size(ec) : 0;
            listing << (is_dir ? "d" : "-") << "rw-r--r-- 1 owner group " << size
                    << " Jan 01 00:00 " << entry.path().filename().string() << "\r\n";
        }
    }

    bool ok = true;
    try {
        write_all(data_fd, listing.str());
    } catch (const std::exception &) {
        ok = false;
    }
    ::shutdown(data_fd, SHUT_RDWR);
    ::close(data_fd);

    send_reply(ok ? 226 : 426, ok ? "Transfer complete" : "Connection closed; transfer aborted");
    return true;
}

bool FtpSession::cmd_stor(const std::string &arg) {
    if (!authenticated_) {
        send_reply(530, "Not logged in");
        return true;
    }
    if (arg.empty()) {
        send_reply(501, "STOR requires a filename");
        return true;
    }

    fs::path target;
    try {
        target = resolve_and_check(inbound_root_, arg);
    } catch (const FtpSandboxViolation &e) {
        send_reply(550, std::string("Permission denied: ") + e.what());
        return true;
    }

    int data_fd;
    try {
        send_reply(150, "Ready to receive " + arg);
        data_fd = open_data_connection();
    } catch (const std::exception &e) {
        send_reply(425, std::string("Cannot open data connection: ") + e.what());
        return true;
    }

    std::ofstream out(target, std::ios::binary | std::ios::trunc);
    if (!out) {
        ::shutdown(data_fd, SHUT_RDWR);
        ::close(data_fd);
        send_reply(451, "Failed to open destination file");
        return true;
    }

    char buf[8192];
    long long total = 0;
    bool failed = false;
    while (true) {
        ssize_t n = ::recv(data_fd, buf, sizeof(buf), 0);
        if (n < 0) {
            failed = true;
            break;
        }
        if (n == 0) break;
        out.write(buf, n);
        total += n;
    }
    out.close();
    ::shutdown(data_fd, SHUT_RDWR);
    ::close(data_fd);

    if (failed) {
        send_reply(426, "Connection closed; transfer aborted");
        return true;
    }

    send_reply(226, "Transfer complete");
    server_.notify_file_received(FileEvent{username_, fs::absolute(target).string(), total});
    return true;
}

bool FtpSession::cmd_retr(const std::string &arg) {
    if (!authenticated_) {
        send_reply(530, "Not logged in");
        return true;
    }
    if (arg.empty()) {
        send_reply(501, "RETR requires a filename");
        return true;
    }

    fs::path source;
    try {
        source = resolve_and_check(outbound_root_, arg);
    } catch (const FtpSandboxViolation &e) {
        send_reply(550, std::string("Permission denied: ") + e.what());
        return true;
    }

    std::error_code ec;
    if (!fs::is_regular_file(source, ec)) {
        send_reply(550, "File not found: " + arg);
        return true;
    }

    std::ifstream in(source, std::ios::binary);
    if (!in) {
        send_reply(451, "Failed to open source file");
        return true;
    }

    int data_fd;
    try {
        send_reply(150, "Sending " + arg);
        data_fd = open_data_connection();
    } catch (const std::exception &e) {
        send_reply(425, std::string("Cannot open data connection: ") + e.what());
        return true;
    }

    char buf[8192];
    long long total = 0;
    bool failed = false;
    while (in) {
        in.read(buf, sizeof(buf));
        std::streamsize n = in.gcount();
        if (n <= 0) break;
        const char *p = buf;
        std::streamsize remaining = n;
        while (remaining > 0) {
            ssize_t sent = ::send(data_fd, p, static_cast<size_t>(remaining), 0);
            if (sent <= 0) {
                failed = true;
                break;
            }
            p += sent;
            remaining -= sent;
        }
        if (failed) break;
        total += n;
    }
    ::shutdown(data_fd, SHUT_RDWR);
    ::close(data_fd);

    if (failed) {
        send_reply(426, "Connection closed; transfer aborted");
        return true;
    }

    send_reply(226, "Transfer complete");
    server_.notify_file_sent(FileEvent{username_, fs::absolute(source).string(), total});
    return true;
}

bool FtpSession::cmd_quit() {
    send_reply(221, "Goodbye");
    return false;
}

}  // namespace FtpCommEngine
