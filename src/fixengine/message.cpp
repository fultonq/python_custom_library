#include "message.h"

#include <cstdio>
#include <ctime>

namespace fixengine {

namespace {
constexpr char SOH = '\x01';
constexpr char kBeginString[] = "8=FIX.4.2";

unsigned int checksum_of(const std::string &data) {
    unsigned int sum = 0;
    for (unsigned char c : data) sum += c;
    return sum % 256;
}

std::string format_checksum(unsigned int value) {
    char buf[8];
    std::snprintf(buf, sizeof(buf), "%03u", value);
    return std::string(buf);
}
}  // namespace

std::string format_sending_time(std::chrono::system_clock::time_point tp) {
    using namespace std::chrono;
    std::time_t t = system_clock::to_time_t(tp);
    std::tm utc{};
    gmtime_r(&t, &utc);
    auto ms = duration_cast<milliseconds>(tp.time_since_epoch()) % 1000;

    char buf[64];
    std::snprintf(buf, sizeof(buf), "%04d%02d%02d-%02d:%02d:%02d.%03d",
                  utc.tm_year + 1900, utc.tm_mon + 1, utc.tm_mday,
                  utc.tm_hour, utc.tm_min, utc.tm_sec,
                  static_cast<int>(ms.count()));
    return std::string(buf);
}

void FixMessage::set(int tag, std::string value) {
    fields_.emplace_back(tag, std::move(value));
}

bool FixMessage::has(int tag) const {
    for (const auto &f : fields_) {
        if (f.first == tag) return true;
    }
    return false;
}

std::string FixMessage::get(int tag) const {
    for (const auto &f : fields_) {
        if (f.first == tag) return f.second;
    }
    throw FixSessionError("missing required FIX tag " + std::to_string(tag));
}

int FixMessage::msg_seq_num() const { return std::stoi(get(34)); }

std::string FixMessage::msg_type() const { return get(35); }

std::string FixMessage::encode(const std::string &msg_type,
                                const std::string &sender_comp_id,
                                const std::string &target_comp_id,
                                int seq_num,
                                std::chrono::system_clock::time_point sending_time) const {
    std::string body;
    body += "35=" + msg_type + SOH;
    body += "49=" + sender_comp_id + SOH;
    body += "56=" + target_comp_id + SOH;
    body += "34=" + std::to_string(seq_num) + SOH;
    body += "52=" + format_sending_time(sending_time) + SOH;
    for (const auto &f : fields_) {
        body += std::to_string(f.first) + "=" + f.second + SOH;
    }

    std::string prefix = std::string(kBeginString) + SOH + "9=" + std::to_string(body.size()) + SOH;
    std::string without_checksum = prefix + body;
    std::string trailer = "10=" + format_checksum(checksum_of(without_checksum)) + SOH;
    return without_checksum + trailer;
}

FixMessage FixMessage::parse(const std::string &raw) {
    size_t soh1 = raw.find(SOH);
    if (soh1 == std::string::npos || raw.compare(0, soh1, kBeginString) != 0) {
        throw FixSessionError("invalid or missing BeginString (tag 8)");
    }
    size_t soh2 = raw.find(SOH, soh1 + 1);
    if (soh2 == std::string::npos || raw.compare(soh1 + 1, 2, "9=") != 0) {
        throw FixSessionError("invalid or missing BodyLength (tag 9)");
    }
    int declared_len = std::stoi(raw.substr(soh1 + 3, soh2 - (soh1 + 3)));

    size_t checksum_soh = raw.rfind(std::string(1, SOH) + "10=");
    if (checksum_soh == std::string::npos) {
        throw FixSessionError("missing CheckSum (tag 10)");
    }

    size_t body_start = soh2 + 1;
    size_t body_end = checksum_soh + 1;  // includes the trailing SOH of the last body field
    int actual_len = static_cast<int>(body_end - body_start);
    if (actual_len != declared_len) {
        throw FixSessionError("BodyLength mismatch: declared " + std::to_string(declared_len) +
                               " actual " + std::to_string(actual_len));
    }

    std::string without_checksum = raw.substr(0, body_end);
    unsigned int expected_checksum = checksum_of(without_checksum);

    size_t checksum_value_start = checksum_soh + 1 + 3;  // skip SOH + "10="
    size_t checksum_end = raw.find(SOH, checksum_value_start);
    if (checksum_end == std::string::npos) {
        throw FixSessionError("malformed CheckSum field");
    }
    unsigned int actual_checksum =
        static_cast<unsigned int>(std::stoul(raw.substr(checksum_value_start, checksum_end - checksum_value_start)));
    if (actual_checksum != expected_checksum) {
        throw FixSessionError("checksum mismatch: expected " + format_checksum(expected_checksum) +
                               " got " + format_checksum(actual_checksum));
    }

    FixMessage msg;
    size_t pos = 0;
    while (pos < raw.size()) {
        size_t next = raw.find(SOH, pos);
        if (next == std::string::npos) break;
        std::string token = raw.substr(pos, next - pos);
        size_t eq = token.find('=');
        if (eq == std::string::npos) {
            throw FixSessionError("malformed field (no '='): " + token);
        }
        int tag = std::stoi(token.substr(0, eq));
        msg.set(tag, token.substr(eq + 1));
        pos = next + 1;
    }
    return msg;
}

}  // namespace fixengine
