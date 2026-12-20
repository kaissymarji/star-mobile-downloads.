#include "host.hpp"
#include <cstdlib>
#include <deque>

using namespace v200p2;
static void require(bool ok) { if (!ok) std::abort(); }

class FakeCan final : public CanTransport {
public:
    uint32_t first_part = 12345678;
    uint32_t second_part = 12345678;
    unsigned queries = 0;
    unsigned trials = 0;
    unsigned exits = 0;
    uint8_t trial_status = 0x00;
    std::deque<Frame> replies;
    bool open() override { return true; }
    void close() override {}
    std::string error() const override { return ""; }
    void drain() override { replies.clear(); }
    bool receive(Frame &frame, uint32_t) override {
        if (replies.empty()) return false;
        frame = replies.front();
        replies.pop_front();
        return true;
    }
    bool send(const Frame &frame) override {
        if (frame.id != 0xffffe || !frame.extended || frame.length != 8) return false;
        if (frame.data[0] == 0xff && frame.data[1] == 0xc8) ++exits;
        if (frame.data[0] == 0x50 && frame.data[1] == 0x88) {
            uint32_t part = queries++ == 0 ? first_part : second_part;
            Frame reply{};
            reply.id = 3; reply.extended = true; reply.length = 8;
            reply.data[0] = 0x50; reply.data[1] = 0x8e;
            for (int i = 7; i >= 2; --i) {
                unsigned pair = part % 100;
                reply.data[i] = uint8_t((pair / 10 << 4) | (pair % 10));
                part /= 100;
            }
            replies.push_back(reply);
        }
        if (frame.data[0] == 0x50 && frame.data[1] == 0xbe) {
            ++trials;
            Frame reply{};
            reply.id = 3; reply.extended = true; reply.length = 8;
            reply.data[0] = 0x50; reply.data[1] = 0xb9;
            reply.data[2] = trial_status;
            replies.push_back(reply);
        }
        return true;
    }
};

class NoTap final : public TimingTap {
public:
    bool open() override { return false; }
    void close() override {}
    bool arm(uint32_t) override { std::abort(); }
    bool result(uint32_t, TapResult &) override { std::abort(); }
    std::string error() const override { return "no tap"; }
};

class GoodTap final : public TimingTap {
public:
    uint8_t reply_status = 0x02;
    bool open() override { return true; }
    void close() override {}
    bool arm(uint32_t) override { return true; }
    bool result(uint32_t, TapResult &value) override {
        value.valid = true;
        value.gap_ns = 100000;
        value.request_seen = true;
        value.reply_seen = true;
        value.reply_status = reply_status;
        return true;
    }
    std::string error() const override { return ""; }
};

int main() {
    std::atomic<bool> stop{false};
    NoTap tap;
    p2::Pin pin{};
    {
        FakeCan can;
        P2Session session(can, tap, stop, 1, 0, 0);
        uint32_t part = 0;
        require(session.identify(part) == IdentifyResult::Ok && part == 12345678);
        require(session.verify_known_pin(pin));
        require(can.trials == 2 && can.queries == 2 && can.exits >= 2);
    }
    {
        FakeCan can;
        can.second_part = 87654321;
        P2Session session(can, tap, stop, 1, 0, 0);
        uint32_t part = 0;
        require(session.identify(part) == IdentifyResult::Ok);
        require(!session.verify_known_pin(pin));
        require(can.trials == 1);
    }
    {
        FakeCan can;
        can.first_part = 0;
        P2Session session(can, tap, stop, 1, 0, 0);
        uint32_t part = 1;
        require(session.identify(part) == IdentifyResult::WrongPart);
    }
    {
        FakeCan can;
        can.trial_status = 0x01;
        GoodTap good_tap;
        good_tap.reply_status = 0x01;
        P2Session session(can, good_tap, stop, 1, 0, 0);
        uint32_t part = 0;
        require(session.identify(part) == IdentifyResult::Ok);
        const auto reply = session.exchange(p2::makeUnlockRequest(pin), 2000, 1000);
        require(reply.status == p2::ExchangeStatus::CanUnavailable &&
                session.error().find("status 0x01") != std::string::npos &&
                session.error().find("data=50 B9 01") != std::string::npos &&
                can.trials == 1);
        require(!session.preflight(1) && can.trials == 2);
    }
}
