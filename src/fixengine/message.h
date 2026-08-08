#ifndef FIXENGINE_MESSAGE_H
#define FIXENGINE_MESSAGE_H

#include <chrono>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace fixengine {

// Raised for any FIX-level protocol violation (bad checksum, bad body
// length, missing required field, sequence gap, heartbeat timeout, ...).
// Translated to a Python exception in bindings.cpp.
class FixSessionError : public std::runtime_error {
public:
    explicit FixSessionError(const std::string &what) : std::runtime_error(what) {}
};

// An ordered set of FIX tag=value fields. Order matters for encode() (the
// header/trailer must appear in a fixed position) and is preserved as-is
// for body fields set by the caller.
class FixMessage {
public:
    void set(int tag, std::string value);
    bool has(int tag) const;
    std::string get(int tag) const;  // throws FixSessionError if missing

    // Builds the full wire-format message: BeginString, BodyLength, the
    // header fields (MsgType, SenderCompID, TargetCompID, MsgSeqNum,
    // SendingTime), then whatever body fields were set via set(), then the
    // CheckSum trailer.
    std::string encode(const std::string &msg_type,
                        const std::string &sender_comp_id,
                        const std::string &target_comp_id,
                        int seq_num,
                        std::chrono::system_clock::time_point sending_time) const;

    // Parses and fully validates a single raw FIX message (BeginString,
    // BodyLength, CheckSum). Throws FixSessionError on any mismatch.
    static FixMessage parse(const std::string &raw);

    int msg_seq_num() const;   // convenience accessor for tag 34
    std::string msg_type() const;  // convenience accessor for tag 35

private:
    std::vector<std::pair<int, std::string>> fields_;
};

// Formats a std::chrono time_point as a FIX UTCTimestamp (tag 52):
// YYYYMMDD-HH:MM:SS.sss
std::string format_sending_time(std::chrono::system_clock::time_point tp);

}  // namespace fixengine

#endif  // FIXENGINE_MESSAGE_H
