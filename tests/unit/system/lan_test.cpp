/**
 * Unit tests for network play on the home network (rex/system/lan.h): what is taken
 * from the wire and what is not. Loopback only.
 */

#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include <rex/cvar.h>
#include <rex/system/lan.h>

using namespace rex::system;

namespace {

// Settings for one test, and off again after it.
struct Setting {
  Setting(const char* address, const char* peers) {
    rex::cvar::SetFlagByName("net_lan", "true");
    rex::cvar::SetFlagByName("net_lan_address", address);
    rex::cvar::SetFlagByName("net_lan_peers", peers);
    lan::Refresh();
  }
  ~Setting() {
    rex::cvar::SetFlagByName("net_lan", "false");
    lan::SetFilter(nullptr);
    lan::SetBuild({});
    lan::Refresh();
    lan::TakeOtherVersion();
  }
};

std::vector<uint8_t> Packet(const std::string& text) {
  std::vector<uint8_t> packet(lan::kHeaderSize + text.size());
  lan::PutHeader(packet.data());
  std::memcpy(packet.data() + lan::kHeaderSize, text.data(), text.size());
  return packet;
}

lan::Play Home(const char* address, uint32_t mask, std::vector<const char*> peers = {}) {
  lan::Play play;
  play.address = lan::ParseAddress(address);
  play.mask = mask;
  for (const char* peer : peers) {
    play.typed.push_back(lan::ParseAddress(peer));
  }
  return play;
}

}  // namespace

TEST_CASE("net_lan: addresses are four numbers and nothing else", "[system][lan]") {
  CHECK(lan::ParseAddress("192.168.1.20") == 0xC0A80114);
  CHECK(lan::ParseAddress(" 10.0.0.1 ") == 0x0A000001);
  CHECK(lan::AddressText(0xC0A80114) == "192.168.1.20");
  for (const char* bad : {"", "1.2.3", "1.2.3.4.5", "1.2.3.256", "1..2.3", "1.2.3.", ".1.2.3",
                          "1.2.3.1000", "a.b.c.d", "1.2.3.4x", "0x7f.0.0.1", "-1.2.3.4"}) {
    INFO(bad);
    CHECK(lan::ParseAddress(bad) == 0);
  }
}

TEST_CASE("net_lan: only loopback and private addresses are a home", "[system][lan]") {
  for (const char* home : {"10.0.0.1", "10.255.255.255", "172.16.0.1", "172.31.255.254",
                           "192.168.0.1", "192.168.255.1"}) {
    INFO(home);
    CHECK(lan::IsPrivate(lan::ParseAddress(home)));
  }
  for (const char* other :
       {"9.255.255.255", "11.0.0.1", "172.15.255.255", "172.32.0.1", "192.167.1.1", "192.169.1.1",
        "8.8.8.8", "169.254.1.1", "0.0.0.0", "255.255.255.255"}) {
    INFO(other);
    CHECK_FALSE(lan::IsPrivate(lan::ParseAddress(other)));
  }
}

TEST_CASE("net_lan: off, and what it refuses", "[system][lan]") {
  rex::cvar::SetFlagByName("net_lan", "false");
  lan::Refresh();
  CHECK_FALSE(lan::Enabled());
  CHECK(lan::Problem().empty());
  CHECK(lan::PlayerXuid(0xB13EBABEBABEBABE) == 0xB13EBABEBABEBABE);
  for (uint32_t own : lan::OwnAddresses()) {
    CHECK(lan::IsPrivate(own));
  }
  {
    Setting on("127.0.0.2", "127.0.0.3");
    REQUIRE(lan::Enabled());
    CHECK(lan::Current()->ToWire(1000) == 31000);
    CHECK(lan::Current()->ToTitle(31002) == 1002);
    CHECK(lan::Current()->ToWire(0) == 0);
    CHECK(lan::PlayerXuid(0xB13EBABEBABEBABE) == 0xB13EBABEBABE0002);
  }
  for (auto [address, peers] : {std::pair{"8.8.8.8", ""},
                                {"127.0.0.2", "8.8.8.8"},
                                {"127.0.0.2", "127.0.0.3,nonsense"},
                                {"nonsense", ""},
                                {"10.254.253.252", ""}}) {  // (the last: not this machine's)
    INFO(address << " with " << peers);
    Setting on(address, peers);
    CHECK_FALSE(lan::Enabled());
    CHECK_FALSE(lan::Problem().empty());
  }
}

TEST_CASE("net_lan: which machines it plays with", "[system][lan]") {
  const auto at = [](const char* text) { return lan::ParseAddress(text); };
  const lan::Play open = Home("192.168.1.20", 0xFFFFFF00);
  CHECK(open.Allowed(at("192.168.1.30")));
  CHECK_FALSE(open.Allowed(at("192.168.1.20")));  // itself: its own broadcast
  CHECK_FALSE(open.Allowed(at("192.168.2.30")));  // another network
  CHECK_FALSE(open.Allowed(at("10.0.0.5")));
  CHECK_FALSE(open.Allowed(at("8.8.8.8")));
  CHECK_FALSE(open.Allowed(at("127.0.0.1")));
  const lan::Play typed = Home("192.168.1.20", 0xFFFFFF00, {"192.168.1.30"});
  CHECK(typed.Allowed(at("192.168.1.30")));
  CHECK_FALSE(typed.Allowed(at("192.168.1.31")));
  const lan::Play loopback = Home("127.0.0.2", 0xFF000000);
  CHECK(loopback.Allowed(at("127.0.0.3")));
  CHECK_FALSE(loopback.Allowed(at("192.168.1.30")));
}

TEST_CASE("net_lan: only this title's packets, of this version, reach it", "[system][lan]") {
  Setting on("127.0.0.2", "127.0.0.3");
  const auto play = lan::Current();
  REQUIRE(play);
  const uint32_t peer = lan::ParseAddress("127.0.0.3");
  const auto check = [&](const std::vector<uint8_t>& packet, uint32_t from = 0) {
    // (Its own allocation, so that a read past the end is caught by a checker.)
    auto exact = std::make_unique<uint8_t[]>(packet.size());
    std::memcpy(exact.get(), packet.data(), packet.size());
    return lan::Check(*play, 1000, from ? from : peer, exact.get(), packet.size());
  };
  lan::SetBuild({0x58410B1D, 1003001});
  const auto good = Packet("hello");
  CHECK(check(good) == lan::Arrived::kForTitle);
  CHECK(check(good, lan::ParseAddress("192.168.1.5")) == lan::Arrived::kDropped);
  for (size_t size = 0; size <= lan::kHeaderSize; ++size) {
    CHECK(check({good.begin(), good.begin() + size}) == lan::Arrived::kDropped);
  }
  CHECK(check(Packet(std::string(lan::kLargestPacket, 'x'))) == lan::Arrived::kForTitle);
  CHECK(check(Packet(std::string(lan::kLargestPacket + 1, 'x'))) == lan::Arrived::kDropped);
  auto bent = good;
  bent[0] ^= 1;
  CHECK(check(bent) == lan::Arrived::kDropped);

  lan::SetBuild({0x58410B1E, 1003001});
  const auto another_title = Packet("hello");
  lan::SetBuild({0x58410B1D, 1002016});
  const auto older = Packet("hello"), older_empty = Packet("");
  lan::SetBuild({0x58410B1D, 1003001});
  CHECK(check(another_title) == lan::Arrived::kDropped);
  CHECK_FALSE(lan::TakeOtherVersion());
  CHECK(check(older) == lan::Arrived::kOtherVersion);
  auto other = lan::TakeOtherVersion();
  REQUIRE(other);
  CHECK(other->address == peer);
  CHECK(lan::VersionText(other->version) == "1.2.16");
  CHECK_FALSE(lan::TakeOtherVersion());
  // The answer to such a packet is an empty one, and that one gets no answer.
  CHECK(check(older_empty) == lan::Arrived::kDropped);
  CHECK(lan::TakeOtherVersion());

  lan::SetFilter([](uint16_t port, uint32_t, const uint8_t* data, size_t size) {
    return port == 1000 && size == 5 && data[0] == 'h';
  });
  CHECK(check(good) == lan::Arrived::kForTitle);
  CHECK(check(Packet("jello")) == lan::Arrived::kDropped);
}
