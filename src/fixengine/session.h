#ifndef FIXENGINE_SESSION_H
#define FIXENGINE_SESSION_H

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <thread>

#include "message.h"

namespace fixengine {

enum class Role { Initiator, Acceptor };

enum class State { Disconnected, AwaitingLogon, Active, AwaitingLogoutAck, LoggedOut };

struct NewOrderSingle {
    std::string cl_ord_id;
    std::string symbol;
    char side = '1';      // '1' = Buy, '2' = Sell
    char ord_type = '2';  // '1' = Market, '2' = Limit
    double order_qty = 0.0;
    double price = 0.0;  // ignored for Market orders
};

struct ExecutionReport {
    std::string order_id;
    std::string cl_ord_id;
    std::string exec_id;
    char exec_type = '0';   // '0' = New, 'F' = Trade/Fill, '4' = Canceled, ...
    char ord_status = '0';  // '0' = New, '1' = Partially filled, '2' = Filled, ...
    std::string symbol;
    char side = '1';
    double last_shares = 0.0;
    double last_px = 0.0;
    double leaves_qty = 0.0;
    double cum_qty = 0.0;
    double avg_px = 0.0;
};

// A single FIX 4.2 session: owns one TCP connection, the Logon/Heartbeat/
// TestRequest/Logout state machine, and a background thread that services
// the connection for the lifetime of the session. One instance plays either
// the Initiator or Acceptor role; a loopback demo uses one of each.
//
// Thread-safety: connect()/accept() must be called once, from the thread
// that will "own" this session. After that, send_new_order_single(),
// send_execution_report(), and logout() may be called from any thread
// (a single internal mutex serializes writes and outgoing sequence
// numbers). Registered callbacks (on_logon, on_new_order_single, ...) are
// invoked from the internal background thread, not the caller's thread.
class FixSession {
public:
    FixSession(Role role, std::string sender_comp_id, std::string target_comp_id,
               int heartbeat_interval_sec);
    ~FixSession();

    FixSession(const FixSession &) = delete;
    FixSession &operator=(const FixSession &) = delete;

    // Initiator: connect out and perform the Logon handshake. Blocks until
    // Logon completes, then starts the background I/O thread.
    void connect(const std::string &host, uint16_t port);

    // Acceptor: bind, listen, and accept a single inbound connection, then
    // perform the Logon handshake. Blocks until Logon completes, then
    // starts the background I/O thread.
    void accept(uint16_t port);

    void send_new_order_single(const NewOrderSingle &order);
    void send_execution_report(const ExecutionReport &report);
    void logout(const std::string &text = "");

    // Blocks (without holding any lock) until the background I/O thread has
    // exited, closing the socket first if it's still open. Safe to call
    // after logout() has completed, or to force a shutdown.
    void close();

    State state() const { return state_.load(); }

    void on_logon(std::function<void()> cb) { on_logon_ = std::move(cb); }
    void on_logout(std::function<void()> cb) { on_logout_ = std::move(cb); }
    void on_new_order_single(std::function<void(NewOrderSingle)> cb) {
        on_new_order_single_ = std::move(cb);
    }
    void on_execution_report(std::function<void(ExecutionReport)> cb) {
        on_execution_report_ = std::move(cb);
    }
    void on_session_error(std::function<void(std::string)> cb) {
        on_session_error_ = std::move(cb);
    }

    // Fired for every complete FIX message actually sent or received, with
    // the exact wire bytes (real SOH (0x01) field delimiters, not "|" --
    // that's only ever a display convention, applied by the caller if it
    // wants one). direction is "SENT" or "RECV". Lets a caller inspect
    // live wire traffic instead of reconstructing messages separately.
    void on_raw_message(std::function<void(std::string, std::string)> cb) {
        on_raw_message_ = std::move(cb);
    }

private:
    void run_io_loop();
    // Blocks (synchronously, on the calling thread) until one full message
    // has been read off the wire. Used only during the Logon handshake,
    // before the background thread exists.
    FixMessage read_one_message_blocking();
    // Pulls one complete raw FIX message out of recv_buffer_, if present.
    std::optional<std::string> try_extract_message();
    // Returns false if the loop should stop after this message.
    bool handle_message(const FixMessage &msg);
    void send_message(const std::string &msg_type, const FixMessage &msg);
    void send_heartbeat(const std::string &test_req_id = "");
    void send_test_request();
    void fail(const std::string &reason);
    void close_socket();
    void log_raw(const std::string &direction, const std::string &raw);

    Role role_;
    std::string sender_comp_id_;
    std::string target_comp_id_;
    std::chrono::seconds heartbeat_interval_;

    int fd_ = -1;
    int listen_fd_ = -1;
    std::thread io_thread_;
    std::mutex send_mutex_;
    std::mutex socket_mutex_;

    std::atomic<State> state_{State::Disconnected};
    std::atomic<bool> stop_requested_{false};
    int next_outgoing_seq_ = 1;
    int expected_incoming_seq_ = 1;

    std::chrono::steady_clock::time_point last_sent_;
    std::chrono::steady_clock::time_point last_received_;
    bool test_request_pending_ = false;
    std::chrono::steady_clock::time_point test_request_sent_;
    int test_req_id_counter_ = 0;

    std::string recv_buffer_;

    std::function<void()> on_logon_;
    std::function<void()> on_logout_;
    std::function<void(NewOrderSingle)> on_new_order_single_;
    std::function<void(ExecutionReport)> on_execution_report_;
    std::function<void(std::string)> on_session_error_;
    std::function<void(std::string, std::string)> on_raw_message_;
};

}  // namespace fixengine

#endif  // FIXENGINE_SESSION_H
