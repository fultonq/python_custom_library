#include "server.h"

#include <algorithm>
#include <arpa/inet.h>
#include <cerrno>
#include <cstring>
#include <iomanip>
#include <netinet/in.h>
#include <random>
#include <sstream>
#include <sys/socket.h>
#include <unistd.h>

#include "session.h"

namespace FtpCommEngine {

namespace fs = std::filesystem;

namespace {

std::string generate_salt() {
    std::random_device rd;
    std::ostringstream oss;
    for (int i = 0; i < 8; i++) {
        oss << std::hex << std::setw(2) << std::setfill('0') << (rd() % 256);
    }
    return oss.str();
}

// NOTE: this is deliberately NOT a cryptographic hash -- std::hash offers
// no security guarantees, and this codebase has no crypto dependency. It
// only avoids keeping raw passwords sitting in server memory; it is not a
// real security boundary. FTP itself transmits credentials in clear text
// on the wire regardless of this -- a real deployment needs FTPS/TLS,
// which is out of scope here.
std::string hash_password(const std::string &salt, const std::string &password) {
    size_t h = std::hash<std::string>{}(salt + password);
    std::ostringstream oss;
    oss << std::hex << std::setw(16) << std::setfill('0') << h;
    return oss.str();
}

std::string errno_message(const std::string &what) {
    return what + ": " + std::strerror(errno);
}

}  // namespace

FtpServer::FtpServer(FtpServerConfiguration config) : config_(std::move(config)) {}

FtpServer::~FtpServer() {
    if (running_.load()) {
        stop();
    }
}

void FtpServer::register_user(const std::string &username, const std::string &password,
                               const std::string &isolated_subfolder) {
    std::string salt = generate_salt();
    UserRecord record{hash_password(salt, password), salt, isolated_subfolder};
    {
        std::lock_guard<std::mutex> lock(users_mutex_);
        users_[username] = record;
    }
    std::error_code ec;
    fs::create_directories(inbound_root(username), ec);
    fs::create_directories(outbound_root(username), ec);
}

bool FtpServer::authenticate(const std::string &username, const std::string &password) const {
    std::lock_guard<std::mutex> lock(users_mutex_);
    auto it = users_.find(username);
    if (it == users_.end()) return false;
    return it->second.password_hash == hash_password(it->second.salt, password);
}

bool FtpServer::user_exists(const std::string &username) const {
    std::lock_guard<std::mutex> lock(users_mutex_);
    return users_.find(username) != users_.end();
}

std::filesystem::path FtpServer::user_root(const std::string &username, const char *leg) const {
    std::lock_guard<std::mutex> lock(users_mutex_);
    auto it = users_.find(username);
    if (it == users_.end()) {
        throw std::runtime_error("unknown user: " + username);
    }
    return fs::path(config_.root_storage_directory) / leg / it->second.isolated_subfolder;
}

std::filesystem::path FtpServer::inbound_root(const std::string &username) const {
    return user_root(username, "inbound");
}

std::filesystem::path FtpServer::outbound_root(const std::string &username) const {
    return user_root(username, "outbound");
}

void FtpServer::notify_file_received(const FileEvent &event) const {
    if (on_file_received_) on_file_received_(event);
}

void FtpServer::notify_file_sent(const FileEvent &event) const {
    if (on_file_sent_) on_file_sent_(event);
}

void FtpServer::notify_error(const std::string &message) const {
    if (on_error_) on_error_(message);
}

std::pair<int, int> FtpServer::allocate_pasv_listener() const {
    for (int port = config_.data_port_range_start; port <= config_.data_port_range_end; ++port) {
        int fd = ::socket(AF_INET, SOCK_STREAM, 0);
        if (fd < 0) continue;
        int opt = 1;
        ::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = INADDR_ANY;
        addr.sin_port = htons(static_cast<uint16_t>(port));

        if (::bind(fd, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) == 0 &&
            ::listen(fd, 1) == 0) {
            return {fd, port};
        }
        ::close(fd);
    }
    throw std::runtime_error("no free PASV port available in configured range");
}

void FtpServer::start() {
    if (running_.load()) {
        throw std::runtime_error("server is already running");
    }
    stop_requested_ = false;

    listen_fd_ = ::socket(AF_INET, SOCK_STREAM, 0);
    if (listen_fd_ < 0) {
        throw std::runtime_error(errno_message("socket() failed"));
    }
    int opt = 1;
    ::setsockopt(listen_fd_, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(static_cast<uint16_t>(config_.port));
    if (config_.listen_address.empty() || config_.listen_address == "0.0.0.0") {
        addr.sin_addr.s_addr = INADDR_ANY;
    } else if (::inet_pton(AF_INET, config_.listen_address.c_str(), &addr.sin_addr) != 1) {
        ::close(listen_fd_);
        listen_fd_ = -1;
        throw std::runtime_error("invalid listen_address: " + config_.listen_address);
    }

    if (::bind(listen_fd_, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) != 0) {
        std::string msg = errno_message("bind() failed");
        ::close(listen_fd_);
        listen_fd_ = -1;
        throw std::runtime_error(msg);
    }
    if (::listen(listen_fd_, config_.max_connections) != 0) {
        std::string msg = errno_message("listen() failed");
        ::close(listen_fd_);
        listen_fd_ = -1;
        throw std::runtime_error(msg);
    }

    running_ = true;
    accept_thread_ = std::thread(&FtpServer::accept_loop, this);
}

void FtpServer::close_listener() {
    std::lock_guard<std::mutex> lock(listener_mutex_);
    if (listen_fd_ >= 0) {
        ::shutdown(listen_fd_, SHUT_RDWR);
        ::close(listen_fd_);
        listen_fd_ = -1;
    }
}

void FtpServer::stop() {
    if (!running_.load()) return;
    stop_requested_ = true;

    close_listener();

    {
        std::lock_guard<std::mutex> lock(sessions_mutex_);
        for (auto &entry : sessions_) {
            entry.session->request_stop();
        }
    }

    if (accept_thread_.joinable()) {
        accept_thread_.join();
    }

    {
        std::lock_guard<std::mutex> lock(sessions_mutex_);
        for (auto &entry : sessions_) {
            if (entry.thread.joinable()) {
                entry.thread.join();
            }
        }
        sessions_.clear();
    }

    running_ = false;
}

void FtpServer::accept_loop() {
    while (!stop_requested_.load()) {
        sockaddr_in client_addr{};
        socklen_t len = sizeof(client_addr);
        int client_fd = ::accept(listen_fd_, reinterpret_cast<sockaddr *>(&client_addr), &len);
        if (client_fd < 0) {
            if (stop_requested_.load()) break;
            continue;
        }
        if (stop_requested_.load()) {
            ::close(client_fd);
            break;
        }

        {
            std::lock_guard<std::mutex> lock(sessions_mutex_);
            // Opportunistically reclaim threads for sessions that already
            // finished on their own (client QUIT/disconnected), so long-
            // running servers don't accumulate joinable-but-done threads.
            sessions_.erase(
                std::remove_if(sessions_.begin(), sessions_.end(),
                                [](SessionEntry &entry) {
                                    if (entry.session->finished()) {
                                        if (entry.thread.joinable()) entry.thread.join();
                                        return true;
                                    }
                                    return false;
                                }),
                sessions_.end());

            if (static_cast<int>(sessions_.size()) >= config_.max_connections) {
                static const char kBusy[] = "421 Too many connections\r\n";
                ::send(client_fd, kBusy, sizeof(kBusy) - 1, 0);
                ::close(client_fd);
                continue;
            }
        }

        auto session = std::make_shared<FtpSession>(*this, client_fd);
        std::thread session_thread([session]() { session->run(); });
        {
            std::lock_guard<std::mutex> lock(sessions_mutex_);
            sessions_.push_back(SessionEntry{session, std::move(session_thread)});
        }
    }
}

}  // namespace FtpCommEngine
