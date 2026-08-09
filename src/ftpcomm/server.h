#ifndef FTPCOMM_SERVER_H
#define FTPCOMM_SERVER_H

#include <atomic>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

namespace FtpCommEngine {

class FtpSession;  // full definition only needed in server.cpp

struct FtpServerConfiguration {
    std::string listen_address = "0.0.0.0";
    int port = 2121;
    int max_connections = 32;
    int data_port_range_start = 30000;
    int data_port_range_end = 30100;
    std::string root_storage_directory = "./repository";
};

// Fired for on_file_received/on_file_sent.
struct FileEvent {
    std::string username;
    std::string absolute_path;
    long long size_bytes = 0;
};

// The FTP command/control-channel engine. Owns the listening socket and
// one background thread per accepted client connection (see FtpSession).
//
// Thread-safety: register_user() may be called at any time (guarded
// internally). Event callbacks (on_file_received/on_file_sent/on_error)
// should be registered before start() -- they are read without a lock
// from session threads, matching the same documented convention used by
// FixSession in the fixengine module. start()/stop() are not safe to call
// concurrently with each other.
class FtpServer {
public:
    explicit FtpServer(FtpServerConfiguration config);
    ~FtpServer();

    FtpServer(const FtpServer &) = delete;
    FtpServer &operator=(const FtpServer &) = delete;

    void register_user(const std::string &username, const std::string &password,
                        const std::string &isolated_subfolder);

    // Binds/listens the control port and spawns the background accept
    // loop, then returns -- the server runs entirely in background
    // threads from this point on.
    void start();

    // Signals shutdown, wakes every blocked accept()/recv()/poll() call
    // (shutdown() before close(), same lesson learned in fixengine's
    // FixSession -- close() alone doesn't reliably wake a concurrent
    // blocking call on the same fd), and joins every background thread.
    // Blocks until fully stopped; safe to call from Python with the GIL
    // released.
    void stop();

    bool is_running() const { return running_.load(); }

    void on_file_received(std::function<void(FileEvent)> cb) { on_file_received_ = std::move(cb); }
    void on_file_sent(std::function<void(FileEvent)> cb) { on_file_sent_ = std::move(cb); }
    void on_error(std::function<void(std::string)> cb) { on_error_ = std::move(cb); }

    // --- Internal engine API used by FtpSession; not exposed via bindings. ---
    bool authenticate(const std::string &username, const std::string &password) const;
    bool user_exists(const std::string &username) const;
    std::filesystem::path inbound_root(const std::string &username) const;
    std::filesystem::path outbound_root(const std::string &username) const;
    const FtpServerConfiguration &config() const { return config_; }
    void notify_file_received(const FileEvent &event) const;
    void notify_file_sent(const FileEvent &event) const;
    void notify_error(const std::string &message) const;
    // Binds and listens on the first free port in the configured PASV
    // range. Returns {listening_fd, port}. Throws std::runtime_error if
    // none are free.
    std::pair<int, int> allocate_pasv_listener() const;

private:
    void accept_loop();
    void close_listener();
    std::filesystem::path user_root(const std::string &username, const char *leg) const;

    struct SessionEntry {
        std::shared_ptr<FtpSession> session;
        std::thread thread;
    };

    FtpServerConfiguration config_;

    mutable std::mutex users_mutex_;
    struct UserRecord {
        std::string password_hash;
        std::string salt;
        std::string isolated_subfolder;
    };
    std::unordered_map<std::string, UserRecord> users_;

    int listen_fd_ = -1;
    std::mutex listener_mutex_;
    std::thread accept_thread_;
    std::atomic<bool> running_{false};
    std::atomic<bool> stop_requested_{false};

    std::mutex sessions_mutex_;
    std::vector<SessionEntry> sessions_;

    std::function<void(FileEvent)> on_file_received_;
    std::function<void(FileEvent)> on_file_sent_;
    std::function<void(std::string)> on_error_;
};

}  // namespace FtpCommEngine

#endif  // FTPCOMM_SERVER_H
