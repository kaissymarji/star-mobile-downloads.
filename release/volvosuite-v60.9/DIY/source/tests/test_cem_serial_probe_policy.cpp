#include "CemSerialProbePolicy.h"

#include <cassert>
#include <iostream>
#include <string>

namespace {

constexpr p2::Frame label_a{3, true, 8,
    {0x50, 0x96, 0x00, 0x00, 0x00, 0x19, 0x65, 0x54}};
constexpr p2::Frame label_b{3, true, 8,
    {0x50, 0x96, 0x00, 0x00, 0x04, 0x95, 0x13, 0x41}};

constexpr auto parsed_a = cem_serial_probe::parse(label_a);
constexpr auto parsed_b = cem_serial_probe::parse(label_b);
static_assert(parsed_a.format_valid() && parsed_b.format_valid(),
              "Two photographed P1 replies must parse as BCD candidates");
static_assert(parsed_a.digits[4] == '0' && parsed_a.digits[11] == '4',
              "Parser must preserve all twelve BCD digits");

} // namespace

int main() {
    using cem_serial_probe::State;
    assert(std::string(parsed_a.digits) == "000000196554");
    assert(std::string(parsed_a.token) == "SN1000000196554");
    assert(std::string(parsed_b.digits) == "000004951341");
    assert(std::string(parsed_b.token) == "SN1000004951341");
    assert(std::string(parsed_a.token) != std::string(parsed_b.token));

    auto bad = label_a;
    bad.id = 4;
    assert(cem_serial_probe::parse(bad).state == State::WrongEnvelope);
    bad = label_a;
    bad.extended = false;
    assert(cem_serial_probe::parse(bad).state == State::WrongEnvelope);
    bad = label_a;
    bad.length = 7;
    assert(cem_serial_probe::parse(bad).state == State::WrongEnvelope);
    bad = label_a;
    bad.data[1] = 0x97;
    assert(cem_serial_probe::parse(bad).state == State::WrongEnvelope);

    bad = label_a;
    bad.data[6] = 0xFA;
    assert(cem_serial_probe::parse(bad).state == State::InvalidBcd);
    bad = label_a;
    bad.data[5] = 0x0A;
    assert(cem_serial_probe::parse(bad).state == State::InvalidBcd);
    bad = label_a;
    for (unsigned i = 2; i < 8; ++i) bad.data[i] = 0;
    assert(cem_serial_probe::parse(bad).state == State::Zero);

    assert(cem_serial_probe::assess(false, label_a, 0, bad).state ==
           State::Missing);
    assert(cem_serial_probe::assess(false, label_a, 1, bad).state ==
           State::UnexpectedFrame);
    assert(cem_serial_probe::assess(true, label_a, 1, label_b).state ==
           State::Duplicate);
    bad = label_b;
    bad.id = 4;
    assert(cem_serial_probe::assess(true, label_a, 1, bad).state ==
           State::UnexpectedFrame);
    assert(cem_serial_probe::assess(true, label_a, 0, bad).format_valid());

    std::cout << "CEM serial candidate parser: BCD/envelope/ambiguity OK\n";
}
