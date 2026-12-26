/**
 * Unit tests for the socket exports of xam (NetDll_*), called the way recompiled
 * code calls them: arguments in r3..r10 and then at r1 + 84, r1 + 92, structures
 * in guest memory as the console lays them out. The other end of each packet is a
 * plain host socket on 127.0.0.1.
 */

#include <array>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <functional>
#include <initializer_list>
#include <memory>
#include <string>

#include <catch2/catch_test_macros.hpp>

#include <rex/logging.h>
#include <rex/net/socket.h>
#include <rex/platform.h>
#include <rex/ppc/context.h>
#include <rex/runtime.h>
#include <rex/system/kernel_state.h>
#include <rex/system/thread_state.h>
#include <rex/system/xevent.h>
#include <rex/system/xmemory.h>
#include <rex/system/xthread.h>

#if REX_PLATFORM_WIN32
#include <WinSock2.h>

#include <WS2tcpip.h>
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>
#endif

extern "C" {
REX_FUNC(__imp__NetDll_WSAStartup);
REX_FUNC(__imp__NetDll_socket);
REX_FUNC(__imp__NetDll_closesocket);
REX_FUNC(__imp__NetDll_bind);
REX_FUNC(__imp__NetDll_ioctlsocket);
REX_FUNC(__imp__NetDll_sendto);
REX_FUNC(__imp__NetDll_recvfrom);
REX_FUNC(__imp__NetDll_WSACreateEvent);
REX_FUNC(__imp__NetDll_WSAGetLastError);
REX_FUNC(__imp__NetDll_WSASendTo);
REX_FUNC(__imp__NetDll_WSASetEvent);
REX_FUNC(__imp__NetDll_WSAWaitForMultipleEvents);
}

namespace {

// A guest thread with a runtime around it, and a page of guest memory to put arguments in.
class Guest {
 public:
  explicit Guest(uint8_t* base) : base_(base) {
    page_ = rex::system::kernel_state()->memory()->SystemHeapAlloc(0x1000);
    std::memset(base_ + page_, 0, 0x1000);
  }

  uint32_t at(uint32_t offset) const { return page_ + offset; }
  uint8_t* host(uint32_t address) const { return base_ + address; }

  void put32(uint32_t address, uint32_t value) {
    const uint8_t bytes[4] = {uint8_t(value >> 24), uint8_t(value >> 16), uint8_t(value >> 8),
                              uint8_t(value)};
    std::memcpy(host(address), bytes, 4);
  }
  uint32_t get32(uint32_t address) const {
    const uint8_t* b = host(address);
    return uint32_t(b[0]) << 24 | uint32_t(b[1]) << 16 | uint32_t(b[2]) << 8 | b[3];
  }

  // struct sockaddr_in as it lies in the console's memory: everything in network order.
  void put_sockaddr(uint32_t address, uint16_t port) {
    const uint8_t bytes[16] = {0, 2, uint8_t(port >> 8), uint8_t(port), 127, 0, 0, 1};
    std::memcpy(host(address), bytes, 16);
  }

  uint32_t call(PPCFunc* function, std::initializer_list<uint32_t> args) {
    PPCContext ctx = *rex::runtime::ThreadState::Get()->context();
    ctx.r1.u32 -= 0x100;
    PPCRegister* const registers[8] = {&ctx.r3, &ctx.r4, &ctx.r5, &ctx.r6,
                                       &ctx.r7, &ctx.r8, &ctx.r9, &ctx.r10};
    size_t i = 0;
    for (uint32_t value : args) {
      if (i < 8) {
        registers[i]->u64 = value;
      } else {
        put32(ctx.r1.u32 + 84 + uint32_t(i - 8) * 8, value);
      }
      ++i;
    }
    function(ctx, base_);
    return ctx.r3.u32;
  }

 private:
  uint8_t* base_;
  uint32_t page_;
};

void RunAsGuest(const std::function<void(Guest&)>& body) {
  static bool logging = (rex::InitLogging(), true);
  (void)logging;
  rex::Runtime runtime{std::filesystem::path{}};
  rex::RuntimeConfig config;
  config.tool_mode = true;
  REQUIRE(runtime.Setup(std::move(config)) == 0);
  auto thread = rex::system::object_ref<rex::system::XHostThread>(
      new rex::system::XHostThread(rex::system::kernel_state(), 128 * 1024, 0, [&body, &runtime]() {
        Guest guest(runtime.virtual_membase());
        // WSADATA is 400 bytes on the console.
        guest.call(__imp__NetDll_WSAStartup, {1, 0x0202, guest.at(0x800)});
        body(guest);
        return 0;
      }));
  REQUIRE(thread->Create() == 0);
  REQUIRE(thread->Wait(0, 0, 0, nullptr) == 0);
}

// The peer: a host socket on 127.0.0.1 with a port whose two bytes differ.
class Peer {
 public:
  Peer() {
    do {
      close();
      socket_ = ::socket(AF_INET, SOCK_DGRAM, 0);
      sockaddr_in name{};
      name.sin_family = AF_INET;
      name.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
      ::bind(socket_, reinterpret_cast<sockaddr*>(&name), sizeof(name));
      socklen_t length = sizeof(name);
      ::getsockname(socket_, reinterpret_cast<sockaddr*>(&name), &length);
      port_ = ntohs(name.sin_port);
    } while ((port_ >> 8) == (port_ & 0xFF));
  }
  ~Peer() { close(); }

  uint16_t port() const { return port_; }

  // What arrives within two seconds, and from which port; "" for nothing.
  std::string receive(uint16_t* from_port = nullptr) {
    fd_set set;
    FD_ZERO(&set);
    FD_SET(socket_, &set);
    timeval timeout{2, 0};
    if (::select(int(socket_) + 1, &set, nullptr, nullptr, &timeout) != 1)
      return "";
    char data[64];
    sockaddr_in from{};
    socklen_t length = sizeof(from);
    const int size = int(
        ::recvfrom(socket_, data, sizeof(data), 0, reinterpret_cast<sockaddr*>(&from), &length));
    if (from_port)
      *from_port = ntohs(from.sin_port);
    return size > 0 ? std::string(data, size_t(size)) : "";
  }

  void send(uint16_t to_port, const std::string& text) {
    sockaddr_in to{};
    to.sin_family = AF_INET;
    to.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    to.sin_port = htons(to_port);
    ::sendto(socket_, text.data(), int(text.size()), 0, reinterpret_cast<sockaddr*>(&to),
             sizeof(to));
  }

 private:
  void close() {
    if (socket_ != decltype(socket_)(-1))
      rex::net::socket_close(rex::net::SocketHandle(socket_));
    socket_ = decltype(socket_)(-1);
  }

  decltype(::socket(0, 0, 0)) socket_ = decltype(::socket(0, 0, 0))(-1);
  uint16_t port_ = 0;
};

// A free port of the PC: taken, looked at and given back.
uint16_t FreePort() {
  Peer peer;
  return peer.port();
}

// Offsets in the guest page.
constexpr uint32_t kSockaddr = 0x000, kData = 0x040, kLength = 0x0C0, kBuffers = 0x100,
                   kBytes = 0x120, kOverlapped = 0x140;

bool IsSignaled(uint32_t event) {
  auto object =
      rex::system::kernel_state()->object_table()->LookupObject<rex::system::XEvent>(event);
  uint64_t now = 0;
  return object && object->Wait(0, 0, 0, &now) == 0;
}

}  // namespace

TEST_CASE("sendto keeps the guest's address and port", "[kernel][net]") {
  RunAsGuest([](Guest& guest) {
    Peer peer;
    const uint32_t s = guest.call(__imp__NetDll_socket, {1, 2, 2, 17});
    REQUIRE(s != ~0u);
    guest.put_sockaddr(guest.at(kSockaddr), peer.port());
    std::memcpy(guest.host(guest.at(kData)), "hello", 5);
    CHECK(guest.call(__imp__NetDll_sendto,
                     {1, s, guest.at(kData), 5, 0, guest.at(kSockaddr), 16}) == 5);
    CHECK(peer.receive() == "hello");
    guest.call(__imp__NetDll_closesocket, {1, s});
  });
}

TEST_CASE("recvfrom gives the sender's address and port as the console does", "[kernel][net]") {
  RunAsGuest([](Guest& guest) {
    Peer peer;
    const uint16_t port = FreePort();
    const uint32_t s = guest.call(__imp__NetDll_socket, {1, 2, 2, 17});
    REQUIRE(s != ~0u);
    guest.put_sockaddr(guest.at(kSockaddr), port);
    REQUIRE(guest.call(__imp__NetDll_bind, {1, s, guest.at(kSockaddr), 16}) == 0);
    peer.send(port, "hello");
    std::memset(guest.host(guest.at(kSockaddr)), 0xEE, 16);
    guest.put32(guest.at(kLength), 16);
    CHECK(guest.call(__imp__NetDll_recvfrom,
                     {1, s, guest.at(kData), 64, 0, guest.at(kSockaddr), guest.at(kLength)}) == 5);
    const std::array<uint8_t, 8> expected = {
        0, 2, uint8_t(peer.port() >> 8), uint8_t(peer.port()), 127, 0, 0, 1};
    std::array<uint8_t, 8> actual;
    std::memcpy(actual.data(), guest.host(guest.at(kSockaddr)), 8);
    CHECK(actual == expected);
    guest.call(__imp__NetDll_closesocket, {1, s});
  });
}

TEST_CASE("recvfrom that fails gives no sender", "[kernel][net]") {
  RunAsGuest([](Guest& guest) {
    const uint32_t s = guest.call(__imp__NetDll_socket, {1, 2, 2, 17});
    REQUIRE(s != ~0u);
    guest.put_sockaddr(guest.at(kSockaddr), FreePort());
    REQUIRE(guest.call(__imp__NetDll_bind, {1, s, guest.at(kSockaddr), 16}) == 0);
    guest.put32(guest.at(kLength), 1);
    // FIONBIO: do not wait. Nothing is there.
    REQUIRE(guest.call(__imp__NetDll_ioctlsocket, {1, s, 0x8004667E, guest.at(kLength)}) == 0);
    std::memset(guest.host(guest.at(kSockaddr)), 0xEE, 16);
    guest.put32(guest.at(kLength), 16);
    CHECK(guest.call(__imp__NetDll_recvfrom, {1, s, guest.at(kData), 64, 0, guest.at(kSockaddr),
                                              guest.at(kLength)}) == ~0u);
    for (uint32_t i = 0; i < 16; i += 4) {
      CHECK(guest.get32(guest.at(kSockaddr) + i) == 0);
    }
    guest.call(__imp__NetDll_closesocket, {1, s});
  });
}

TEST_CASE("WSASendTo completes an overlapped request", "[kernel][net]") {
  RunAsGuest([](Guest& guest) {
    Peer peer;
    const uint32_t s = guest.call(__imp__NetDll_socket, {1, 2, 2, 17});
    REQUIRE(s != ~0u);
    const uint32_t event = guest.call(__imp__NetDll_WSACreateEvent, {});
    REQUIRE_FALSE(IsSignaled(event));
    guest.put_sockaddr(guest.at(kSockaddr), peer.port());
    std::memcpy(guest.host(guest.at(kData)), "hello world", 11);
    guest.put32(guest.at(kBuffers) + 0, 5);  // two buffers: "hello" and " world"
    guest.put32(guest.at(kBuffers) + 4, guest.at(kData));
    guest.put32(guest.at(kBuffers) + 8, 6);
    guest.put32(guest.at(kBuffers) + 12, guest.at(kData) + 5);
    std::memset(guest.host(guest.at(kOverlapped)), 0xEE, 16);
    guest.put32(guest.at(kOverlapped) + 16, event);

    CHECK(guest.call(__imp__NetDll_WSASendTo,
                     {1, s, guest.at(kBuffers), 2, guest.at(kBytes), 0, guest.at(kSockaddr), 16,
                      guest.at(kOverlapped), 0}) == 0);
    CHECK(peer.receive() == "hello world");
    CHECK(guest.get32(guest.at(kBytes)) == 11);
    CHECK(guest.get32(guest.at(kOverlapped) + 0) == 0);   // no error
    CHECK(guest.get32(guest.at(kOverlapped) + 4) == 11);  // bytes
    CHECK(IsSignaled(event));

    // Without an overlapped request only the byte count is written.
    guest.put32(guest.at(kBytes), 0);
    CHECK(guest.call(__imp__NetDll_WSASendTo, {1, s, guest.at(kBuffers), 1, guest.at(kBytes), 0,
                                               guest.at(kSockaddr), 16, 0, 0}) == 0);
    CHECK(peer.receive() == "hello");
    CHECK(guest.get32(guest.at(kBytes)) == 5);
    guest.call(__imp__NetDll_closesocket, {1, s});
  });
}

TEST_CASE("WSASendTo reports a send that fails and leaves the request alone", "[kernel][net]") {
  RunAsGuest([](Guest& guest) {
    Peer peer;
    constexpr uint32_t kTooLong = 70000;  // more than a datagram can hold
    const uint32_t data = rex::system::kernel_state()->memory()->SystemHeapAlloc(kTooLong);
    REQUIRE(data != 0);
    const uint32_t s = guest.call(__imp__NetDll_socket, {1, 2, 2, 17});
    REQUIRE(s != ~0u);
    const uint32_t event = guest.call(__imp__NetDll_WSACreateEvent, {});
    guest.put_sockaddr(guest.at(kSockaddr), peer.port());
    guest.put32(guest.at(kBuffers) + 0, kTooLong);
    guest.put32(guest.at(kBuffers) + 4, data);
    guest.put32(guest.at(kBytes), 0xEEEEEEEE);
    std::memset(guest.host(guest.at(kOverlapped)), 0xEE, 16);
    guest.put32(guest.at(kOverlapped) + 16, event);

    CHECK(guest.call(__imp__NetDll_WSASendTo,
                     {1, s, guest.at(kBuffers), 1, guest.at(kBytes), 0, guest.at(kSockaddr), 16,
                      guest.at(kOverlapped), 0}) == ~0u);
#if REX_PLATFORM_WIN32
    CHECK(guest.call(__imp__NetDll_WSAGetLastError, {}) == 10040);  // WSAEMSGSIZE
#endif
    CHECK_FALSE(IsSignaled(event));
    CHECK(guest.get32(guest.at(kBytes)) == 0xEEEEEEEE);
    CHECK(guest.get32(guest.at(kOverlapped) + 0) == 0xEEEEEEEE);
    guest.call(__imp__NetDll_closesocket, {1, s});
  });
}

TEST_CASE("WSAWaitForMultipleEvents says which event, or that the time is up", "[kernel][net]") {
  RunAsGuest([](Guest& guest) {
    const uint32_t first = guest.call(__imp__NetDll_WSACreateEvent, {});
    const uint32_t second = guest.call(__imp__NetDll_WSACreateEvent, {});
    guest.put32(guest.at(kData) + 0, first);
    guest.put32(guest.at(kData) + 4, second);
    const auto wait = [&](uint32_t count, uint32_t all, uint32_t milliseconds) {
      return guest.call(__imp__NetDll_WSAWaitForMultipleEvents,
                        {count, guest.at(kData), all, milliseconds, 0});
    };
    constexpr uint32_t kTimeout = 0x102;
    CHECK(wait(2, 0, 0) == kTimeout);
    const auto start = std::chrono::steady_clock::now();
    CHECK(wait(2, 0, 200) == kTimeout);
    const auto waited = std::chrono::steady_clock::now() - start;
    CHECK(waited >= std::chrono::milliseconds(150));
    CHECK(waited < std::chrono::seconds(5));

    guest.call(__imp__NetDll_WSASetEvent, {second});
    CHECK(wait(2, 0, 200) == 1);         // any: the second one
    CHECK(wait(2, 0, 0xFFFFFFFF) == 1);  // no limit
    CHECK(wait(2, 1, 50) == kTimeout);   // all: the first is not set
    guest.call(__imp__NetDll_WSASetEvent, {first});
    CHECK(wait(2, 1, 50) == 0);
    CHECK(wait(0, 0, 0) == ~0u);
  });
}
