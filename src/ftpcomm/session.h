#ifndef FTPCOMM_SESSION_H
#define FTPCOMM_SESSION_H

#include <atomic>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>

#include "server.h"

namespace FtpCommEngine {

// One accepted control connection: a line-oriented command loop
// (USER/PASS/SYST/TYPE/PASV/PORT/LIST/STOR/RETR/QUIT) plus whatever data
// connection each transfer command opens. Runs entirely on its own
// thread, started and owned by FtpServer.
//
// Scope note: there is no CWD/virtual-filesystem concept. STOR always
// resolves against the authenticated user's *inbound* sandbox root;
// LIST and RETR always resolve against their *outbound* root -- matching
// the two-folder repository layout the server is built around (clients
// upload to inbound, processed results are served back from outbound).
class FtpSession : public std::enable_shared_from_this<FtpSession> {
public:
    FtpSession(FtpServer &server, int control_fd);
    ~FtpSession();

    FtpSession(const FtpSession &) = delete;
    FtpSession &operator=(const FtpSession &) = delete;

    // The full command loop. Called once, from the thread FtpServer
    // spawns for this session; returns when the client disconnects, QUITs,
    // or request_stop() is called from another thread.
    void run();

    // Wakes any blocked socket call on this session (shutdown() then
    // close(), not close() alone -- see FtpServer::stop()'s comment for
    // why). Safe to call from FtpServer's thread while run() is executing
    // on the session's own thread.
    void request_stop();

    bool finished() const { return finished_.load(); }

private:
    bool handle_command(const std::string &line);
    void send_reply(int code, const std::string &text);
    int open_data_connection();
    void close_data_listener();
    void close_control();

    bool cmd_user(const std::string &arg);
    bool cmd_pass(const std::string &arg);
    bool cmd_syst();
    bool cmd_type(const std::string &arg);
    bool cmd_pasv();
    bool cmd_port(const std::string &arg);
    bool cmd_list(const std::string &arg);
    bool cmd_stor(const std::string &arg);
    bool cmd_retr(const std::string &arg);
    bool cmd_quit();

    FtpServer &server_;
    // atomic, not plain int: run()'s loop reads these without the mutex
    // (only the close-once critical section below needs it, to avoid
    // double-closing the real OS fd); atomics make that read well-defined
    // instead of a data race.
    std::atomic<int> control_fd_;
    std::mutex socket_mutex_;

    std::atomic<int> data_listen_fd_{-1};
    bool pasv_pending_ = false;
    std::string active_host_;
    int active_port_ = -1;
    bool active_pending_ = false;

    bool authenticated_ = false;
    std::string pending_username_;
    std::string username_;
    std::filesystem::path inbound_root_;
    std::filesystem::path outbound_root_;

    std::atomic<bool> stop_requested_{false};
    std::atomic<bool> finished_{false};
};

}  // namespace FtpCommEngine

#endif  // FTPCOMM_SESSION_H
