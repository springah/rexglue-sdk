#pragma once
/**
 * @file        system/lan.h
 * @brief       A title's own network play, between machines on one home network.
 *
 * Off unless the setting `net_lan` is on, and then nothing here is used. On, a
 * title's datagram sockets are bound to one address of this machine, loopback or a
 * private one (10.x, 172.16 to 172.31, 192.168.x); a public address is refused for
 * this machine, for a peer and for a packet's sender.
 *
 * On the wire every datagram starts with a header of 12 bytes: "RXL1", the title's
 * id and the version of the program (SetBuild). A packet without it, for another
 * title or from another version never reaches the title. This is not the console's
 * own format, and no console can take part.
 */

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include <fmt/format.h>

namespace rex::system::lan {

inline bool IsLoopback(uint32_t address) {
  return (address >> 24) == 127;
}
inline bool IsPrivate(uint32_t address) {
  return (address >> 24) == 10 || (address >> 20) == 0xAC1 || (address >> 16) == 0xC0A8;
}
// "192.168.1.20" to the number (host order) and back; 0 for anything else.
uint32_t ParseAddress(std::string_view text);
std::string AddressText(uint32_t address);
// This machine's private addresses, for a list to choose from.
std::vector<uint32_t> OwnAddresses();

// The settings as they were read, for the sockets opened with them. Addresses in
// host order.
struct Play {
  uint32_t address = 0;         // this machine's
  uint32_t mask = 0;            // of its network
  std::vector<uint32_t> typed;  // the peers of `net_lan_peers`
  std::vector<uint32_t> to;     // where the title's broadcasts go: those, or the network's own
  bool broadcasting = false;    // no peers are typed in
  uint16_t port_offset = 0;
  std::string name;

  // May this machine send to `other`, and take a packet from it?
  bool Allowed(uint32_t other) const;
  // The title's port on the wire and back. 0 stays 0.
  uint16_t ToWire(uint16_t title_port) const {
    return title_port ? uint16_t(title_port + port_offset) : uint16_t(0);
  }
  uint16_t ToTitle(uint16_t wire_port) const {
    return wire_port ? uint16_t(wire_port - port_offset) : uint16_t(0);
  }
};

// Null while network play is off or has no address it may use.
std::shared_ptr<const Play> Current();
inline bool Enabled() {
  return Current() != nullptr;
}
// Reads the settings again: at once, or while the title has sockets open, when the last
// one closes. (`now`, for tests: at once in any case. An open socket keeps its own.)
void Refresh(bool now = false);
void SocketOpened();
void SocketClosed();
// Why network play is not on although the setting is; empty otherwise. For a player.
std::string Problem();

// An id of this machine's own, from its address. The profile itself is not changed:
// a title's saves are found by its id.
uint64_t PlayerXuid(uint64_t profile_xuid);
void Random(void* data, size_t size);

// ---- what the host program sets, before the title starts
struct Build {
  uint32_t title_id = 0;
  uint32_t version = 0;  // major * 1000000 + minor * 1000 + patch
};
void SetBuild(const Build& build);
std::string VersionText(uint32_t version);
// Looks at a packet before the title gets it (`title_port`: the port it came to).
// False drops it.
using Filter = bool (*)(uint16_t title_port, uint32_t from, const uint8_t* data, size_t size);
void SetFilter(Filter filter);

// The last machine that was refused for its version since the last call.
struct OtherVersion {
  uint32_t address = 0;
  uint32_t version = 0;
};
std::optional<OtherVersion> TakeOtherVersion();

// ---- the datagrams (used by XSocket)
constexpr size_t kHeaderSize = 12;
constexpr size_t kLargestPacket = 1400;  // the title's own bytes
enum class Arrived { kForTitle, kDropped, kOtherVersion };
void PutHeader(uint8_t* header);
Arrived Check(const Play& play, uint16_t title_port, uint32_t from, const uint8_t* packet,
              size_t size);

// ---- a log of the packets, a file of its own (`net_lan_log`)
bool LogOn();
void LogLine(const std::string& line);
template <typename... Args>
void Log(fmt::format_string<Args...> format, Args&&... args) {
  if (LogOn()) {
    LogLine(fmt::format(format, std::forward<Args>(args)...));
  }
}
void LogPacket(bool out, uint16_t local_port, uint32_t address, uint16_t port, const uint8_t* data,
               size_t size);

// ---- receives that wait (NetDll_WSARecvFrom)
// `try_receive` runs on a thread of its own when there is something to read, until
// it returns true: it has completed the request. `cancel` runs instead when the
// socket is closed. One of the two ends the request, never both.
struct PendingReceive {
  uint32_t socket_handle = 0;
  uint32_t overlapped = 0;
  uint64_t native_socket = 0;
  std::function<bool()> try_receive;
  std::function<void()> cancel;
};
void AddPending(PendingReceive pending);
void CancelPending(uint32_t socket_handle);
bool IsPending(uint32_t overlapped);

}  // namespace rex::system::lan
