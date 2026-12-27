/**
 * @file        system/lan.cpp
 * @brief       A title's own network play, between machines on one home network.
 */

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <list>
#include <map>
#include <mutex>
#include <random>
#include <string_view>
#include <thread>

#include <rex/cvar.h>
#include <rex/logging.h>
#include <rex/net/socket.h>
#include <rex/platform.h>
#include <rex/system/lan.h>

#if REX_PLATFORM_WIN32
#include <WinSock2.h>

#include <WS2tcpip.h>
#include <iphlpapi.h>
#else
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#endif

REXCVAR_DEFINE_BOOL(net_lan, false, "Network",
                    "The title's own network play, with machines on the home network. The system's "
                    "firewall may ask then");
REXCVAR_DEFINE_STRING(net_lan_address, "auto", "Network",
                      "net_lan: this machine's address to use, or auto. 127.x, 10.x, 172.16 to "
                      "172.31 or 192.168.x");
REXCVAR_DEFINE_STRING(net_lan_peers, "", "Network",
                      "net_lan: the other machines' addresses with commas between; empty = found "
                      "by broadcast");
REXCVAR_DEFINE_INT32(net_lan_port_offset, 30000, "Network",
                     "net_lan: added to the title's port numbers; the same on every machine");
REXCVAR_DEFINE_STRING(
    net_lan_name, "", "Network",
    "net_lan: this player's name, up to 15 letters; empty = made from the address");
REXCVAR_DEFINE_STRING(net_lan_log, "", "Network",
                      "net_lan: a file for a log of the packets; empty = none");

namespace rex::system::lan {

namespace {

using clock = std::chrono::steady_clock;
using NativeSocket = decltype(::socket(0, 0, 0));

// This machine's IPv4 networks: address and mask.
struct Network {
  uint32_t address, mask;
};
std::vector<Network> OwnNetworks() {
  std::vector<Network> found;
#if REX_PLATFORM_WIN32
  ULONG size = 32 * 1024;
  std::vector<uint8_t> buffer(size);
  auto* list = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buffer.data());
  constexpr ULONG kFlags =
      GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER;
  ULONG result = GetAdaptersAddresses(AF_INET, kFlags, nullptr, list, &size);
  if (result == ERROR_BUFFER_OVERFLOW) {
    buffer.resize(size);
    list = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buffer.data());
    result = GetAdaptersAddresses(AF_INET, kFlags, nullptr, list, &size);
  }
  if (result != NO_ERROR) {
    return found;
  }
  for (auto* adapter = list; adapter; adapter = adapter->Next) {
    if (adapter->OperStatus != IfOperStatusUp) {
      continue;
    }
    for (auto* unicast = adapter->FirstUnicastAddress; unicast; unicast = unicast->Next) {
      const auto* name = reinterpret_cast<const sockaddr_in*>(unicast->Address.lpSockaddr);
      const uint32_t bits = std::min<uint32_t>(unicast->OnLinkPrefixLength, 32);
      found.push_back({ntohl(name->sin_addr.s_addr), bits ? ~uint32_t(0) << (32 - bits) : 0});
    }
  }
#else
  ifaddrs* list = nullptr;
  if (getifaddrs(&list) != 0) {
    return found;
  }
  for (auto* i = list; i; i = i->ifa_next) {
    if (!i->ifa_addr || !i->ifa_netmask || i->ifa_addr->sa_family != AF_INET ||
        !(i->ifa_flags & IFF_UP)) {
      continue;
    }
    found.push_back({ntohl(reinterpret_cast<sockaddr_in*>(i->ifa_addr)->sin_addr.s_addr),
                     ntohl(reinterpret_cast<sockaddr_in*>(i->ifa_netmask)->sin_addr.s_addr)});
  }
  freeifaddrs(list);
#endif
  return found;
}

// The address this machine would send from to reach `to`. Connecting a datagram
// socket only asks for the route; nothing is sent.
uint32_t AddressTowards(uint32_t to) {
#if REX_PLATFORM_WIN32
  WSADATA data;
  WSAStartup(0x0202, &data);  // may come before the title's own; never undone
#endif
  const NativeSocket s = ::socket(AF_INET, SOCK_DGRAM, 0);
  if (s == NativeSocket(-1)) {
    return 0;
  }
  sockaddr_in name{};
  name.sin_family = AF_INET;
  name.sin_addr.s_addr = htonl(to);
  name.sin_port = htons(9);
  socklen_t length = sizeof(name);
  uint32_t address = 0;
  if (::connect(s, reinterpret_cast<sockaddr*>(&name), sizeof(name)) == 0 &&
      ::getsockname(s, reinterpret_cast<sockaddr*>(&name), &length) == 0) {
    address = ntohl(name.sin_addr.s_addr);
  }
  rex::net::socket_close(rex::net::SocketHandle(s));
  return address;
}

struct State {
  std::mutex mutex;
  bool read = false;
  std::shared_ptr<const Play> play;
  std::string problem;
  Build build;
  Filter filter = nullptr;
  std::optional<OtherVersion> other;
  int sockets = 0;
  bool refresh_when_closed = false;
};
State& TheState() {
  static State* state = new State;  // never destroyed: threads may still ask at the end
  return *state;
}

std::shared_ptr<const Play> ReadSettings(std::string& problem) {
  if (!REXCVAR_GET(net_lan)) {
    return nullptr;
  }
  auto play = std::make_shared<Play>();
  std::string_view list = REXCVAR_GET(net_lan_peers);
  while (!list.empty()) {
    const size_t comma = list.find(',');
    const std::string_view text = list.substr(0, comma);
    const uint32_t peer = ParseAddress(text);
    if (IsLoopback(peer) || IsPrivate(peer)) {
      play->typed.push_back(peer);
    } else {
      problem = fmt::format("\"{}\" is not an address of a home network.", text);
      return nullptr;
    }
    list = comma == std::string_view::npos ? std::string_view{} : list.substr(comma + 1);
  }

  const std::string& wanted = REXCVAR_GET(net_lan_address);
  const bool automatic = wanted.empty() || wanted == "auto";
  // Without a peer the way out of the house: 192.0.2.1 is nobody's (RFC 5737).
  play->address = automatic ? AddressTowards(play->typed.empty() ? 0xC0000201 : play->typed[0])
                            : ParseAddress(wanted);
  if (automatic && !play->address) {
    problem = "This PC is not connected to a network.";
    return nullptr;
  }
  if (!IsLoopback(play->address) && !IsPrivate(play->address)) {
    problem = fmt::format("{} is not an address of a home network.",
                          automatic ? AddressText(play->address) : wanted);
    return nullptr;
  }
  if (IsLoopback(play->address)) {
    play->mask = 0xFF000000;
  } else {
    for (const Network& network : OwnNetworks()) {
      if (network.address == play->address) {
        play->mask = network.mask;
      }
    }
    if (!play->mask) {
      problem = fmt::format("{} is not an address of this PC.", AddressText(play->address));
      return nullptr;
    }
  }
  // Loopback and the home network do not reach each other.
  std::erase_if(play->typed, [&](uint32_t peer) {
    return IsLoopback(peer) != IsLoopback(play->address) || peer == play->address;
  });
  play->to = play->typed;
  if (play->typed.empty() && !IsLoopback(play->address)) {
    play->broadcasting = true;
    play->to.push_back(play->address | ~play->mask);
  }
  play->port_offset = uint16_t(std::clamp(REXCVAR_GET(net_lan_port_offset), 0, 60000));
  for (char letter : REXCVAR_GET(net_lan_name)) {
    if (letter >= ' ' && letter <= '~' && play->name.size() < 15) {
      play->name += letter;
    }
  }
  if (play->name.empty()) {
    play->name = fmt::format("Player{}", play->address & 255);
  }
  return play;
}

void Read(State& state) {
  state.read = true;
  state.problem.clear();
  state.play = ReadSettings(state.problem);
  if (state.play) {
    std::string to;
    for (uint32_t peer : state.play->to) {
      to += (to.empty() ? "" : ", ") + AddressText(peer);
    }
    const std::string line = fmt::format("network play: on, address {}, {} {}, port offset {}",
                                         AddressText(state.play->address),
                                         state.play->broadcasting ? "broadcast to" : "peers",
                                         to.empty() ? "none" : to, state.play->port_offset);
    REXSYS_INFO("{}", line);
    LogLine(line);
  } else if (!state.problem.empty()) {
    REXSYS_ERROR("network play stays off: {}", state.problem);
    LogLine("network play stays off: " + state.problem);
  }
}

struct LogFile {
  std::FILE* file = nullptr;
  std::mutex mutex;
  clock::time_point start = clock::now();
  LogFile() {
    const std::string& path = REXCVAR_GET(net_lan_log);
    if (!path.empty()) {
      file = std::fopen(path.c_str(), "w");
    }
  }
};
LogFile& TheLog() {
  static LogFile* log = new LogFile;
  return *log;
}

std::string Hex(const uint8_t* data, size_t size) {
  std::string text;
  for (size_t i = 0; i < size; ++i) {
    text += fmt::format("{:02X}{}", data[i], i % 4 == 3 && i + 1 < size ? " " : "");
  }
  return text;
}

struct Receiver {
  std::mutex mutex;
  std::condition_variable wake;
  std::list<PendingReceive> pending;
  bool running = false;

  void Run() {
    while (true) {
#if REX_PLATFORM_WIN32
      std::vector<WSAPOLLFD> sockets;
#else
      std::vector<pollfd> sockets;
#endif
      {
        std::unique_lock<std::mutex> lock(mutex);
        wake.wait(lock, [this] { return !pending.empty(); });
        for (const auto& p : pending) {
          sockets.push_back({decltype(sockets[0].fd)(p.native_socket), POLLIN, 0});
        }
      }
      // Two milliseconds, so that a request added meanwhile on another socket is not
      // left waiting.
#if REX_PLATFORM_WIN32
      const int ready = WSAPoll(sockets.data(), ULONG(sockets.size()), 2);
#else
      const int ready = ::poll(sockets.data(), sockets.size(), 2);
#endif
      if (ready < 0) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
      }
      if (ready <= 0) {
        continue;
      }
      std::lock_guard<std::mutex> lock(mutex);
      for (const auto& s : sockets) {
        if (!s.revents) {
          continue;
        }
        // (Looked up again: it may have been cancelled, and its number given out anew.)
        for (auto it = pending.begin(); it != pending.end(); ++it) {
          if (decltype(s.fd)(it->native_socket) == s.fd) {
            if (it->try_receive()) {
              pending.erase(it);
            }
            break;
          }
        }
      }
    }
  }
};
Receiver& TheReceiver() {
  static Receiver* receiver = new Receiver;
  return *receiver;
}

void Put32(uint8_t* to, uint32_t value) {
  for (int i = 0; i < 4; ++i) {
    to[i] = uint8_t(value >> (24 - 8 * i));
  }
}
uint32_t Get32(const uint8_t* from) {
  return uint32_t(from[0]) << 24 | uint32_t(from[1]) << 16 | uint32_t(from[2]) << 8 | from[3];
}
constexpr uint8_t kMark[4] = {'R', 'X', 'L', '1'};

}  // namespace

uint32_t ParseAddress(std::string_view text) {
  uint32_t parts[4] = {};
  int part = 0, digits = 0;
  for (char c : text) {
    if (c == ' ') {
      continue;
    }
    if (c == '.') {
      if (!digits || ++part > 3) {
        return 0;
      }
      digits = 0;
    } else if (c >= '0' && c <= '9') {
      parts[part] = parts[part] * 10 + uint32_t(c - '0');
      if (++digits > 3 || parts[part] > 255) {
        return 0;
      }
    } else {
      return 0;
    }
  }
  if (part != 3 || !digits) {
    return 0;
  }
  return parts[0] << 24 | parts[1] << 16 | parts[2] << 8 | parts[3];
}

std::string AddressText(uint32_t address) {
  return fmt::format("{}.{}.{}.{}", address >> 24, address >> 16 & 255, address >> 8 & 255,
                     address & 255);
}

std::vector<uint32_t> OwnAddresses() {
  std::vector<uint32_t> found;
  for (const Network& network : OwnNetworks()) {
    if (IsPrivate(network.address)) {
      found.push_back(network.address);
    }
  }
  return found;
}

bool Play::Allowed(uint32_t other) const {
  if (IsLoopback(address)) {
    return IsLoopback(other);
  }
  if (!typed.empty()) {
    return std::find(typed.begin(), typed.end(), other) != typed.end();
  }
  return IsPrivate(other) && other != address && (other & mask) == (address & mask);
}

std::shared_ptr<const Play> Current() {
  State& state = TheState();
  std::lock_guard<std::mutex> lock(state.mutex);
  if (!state.read) {
    Read(state);
  }
  return state.play;
}

void Refresh(bool now) {
  State& state = TheState();
  std::lock_guard<std::mutex> lock(state.mutex);
  if (state.sockets > 0 && !now) {
    state.refresh_when_closed = true;
    return;
  }
  Read(state);
}

void SocketOpened() {
  State& state = TheState();
  std::lock_guard<std::mutex> lock(state.mutex);
  ++state.sockets;
}

void SocketClosed() {
  State& state = TheState();
  std::lock_guard<std::mutex> lock(state.mutex);
  if (--state.sockets == 0 && std::exchange(state.refresh_when_closed, false)) {
    Read(state);
  }
}

std::string Problem() {
  Current();
  State& state = TheState();
  std::lock_guard<std::mutex> lock(state.mutex);
  return state.problem;
}

uint64_t PlayerXuid(uint64_t profile_xuid) {
  const auto play = Current();
  return play ? (profile_xuid & ~uint64_t(0xFFFF)) | (play->address & 0xFFFF) : profile_xuid;
}

void Random(void* data, size_t size) {
  static std::mutex mutex;
  static std::random_device device;
  std::lock_guard<std::mutex> lock(mutex);
  auto* bytes = static_cast<uint8_t*>(data);
  for (size_t i = 0; i < size; ++i) {
    bytes[i] = uint8_t(device());
  }
}

void SetBuild(const Build& build) {
  State& state = TheState();
  std::lock_guard<std::mutex> lock(state.mutex);
  state.build = build;
}

std::string VersionText(uint32_t version) {
  return fmt::format("{}.{}.{}", version / 1000000, version / 1000 % 1000, version % 1000);
}

void SetFilter(Filter filter) {
  State& state = TheState();
  std::lock_guard<std::mutex> lock(state.mutex);
  state.filter = filter;
}

std::optional<OtherVersion> TakeOtherVersion() {
  State& state = TheState();
  std::lock_guard<std::mutex> lock(state.mutex);
  return std::exchange(state.other, std::nullopt);
}

void PutHeader(uint8_t* header) {
  State& state = TheState();
  std::lock_guard<std::mutex> lock(state.mutex);
  std::memcpy(header, kMark, 4);
  Put32(header + 4, state.build.title_id);
  Put32(header + 8, state.build.version);
}

Arrived Check(const Play& play, uint16_t title_port, uint32_t from, const uint8_t* packet,
              size_t size) {
  const char* why = nullptr;
  Filter filter = nullptr;
  if (!play.Allowed(from)) {
    why = "from a machine this one does not play with";
  } else if (size < kHeaderSize || std::memcmp(packet, kMark, 4) != 0) {
    why = "not from this program";
  } else {
    State& state = TheState();
    std::lock_guard<std::mutex> lock(state.mutex);
    if (Get32(packet + 4) != state.build.title_id) {
      why = "from another game";
    } else if (const uint32_t version = Get32(packet + 8); version != state.build.version) {
      state.other = OtherVersion{from, version};
      Log("dropped {} bytes from {}: version {}, this is {}", size, AddressText(from),
          VersionText(version), VersionText(state.build.version));
      // An empty packet is the answer to one of these (XSocket::RecvFrom): not again.
      return size > kHeaderSize ? Arrived::kOtherVersion : Arrived::kDropped;
    } else if (size == kHeaderSize) {
      return Arrived::kDropped;
    } else if (size > kHeaderSize + kLargestPacket) {
      why = "too long";
    }
    filter = state.filter;
  }
  if (!why && filter && !filter(title_port, from, packet + kHeaderSize, size - kHeaderSize)) {
    why = "not a packet of this title";
  }
  if (why) {
    Log("dropped {} bytes from {} to port {}: {}", size, AddressText(from), title_port, why);
    return Arrived::kDropped;
  }
  return Arrived::kForTitle;
}

bool LogOn() {
  return TheLog().file != nullptr;
}

void LogLine(const std::string& line) {
  LogFile& log = TheLog();
  if (!log.file) {
    return;
  }
  const double t = std::chrono::duration<double>(clock::now() - log.start).count();
  // The time of day as well: to lay two machines' logs beside each other.
  const auto now = std::chrono::duration_cast<std::chrono::milliseconds>(
                       std::chrono::system_clock::now().time_since_epoch())
                       .count();
  std::lock_guard<std::mutex> lock(log.mutex);
  std::fprintf(log.file, "%9.3f  [%lld] %s\n", t, static_cast<long long>(now), line.c_str());
  std::fflush(log.file);
}

// The first ten packets of a port each way whole, of the others the first bytes, and of a
// port with many of them only some; and once a second how many, by port and way.
void LogPacket(bool out, uint16_t local_port, uint32_t address, uint16_t port, const uint8_t* data,
               size_t size) {
  if (!LogOn()) {
    return;
  }
  struct Count {
    size_t packets = 0, bytes = 0, smallest = ~size_t(0), largest = 0, ever = 0;
  };
  static std::mutex mutex;
  static std::map<std::pair<uint16_t, bool>, Count> counts;
  static clock::time_point second = clock::now();
  std::lock_guard<std::mutex> lock(mutex);
  const double elapsed = std::chrono::duration<double>(clock::now() - second).count();
  if (elapsed > 1.0) {
    for (auto& [key, c] : counts) {
      if (c.packets) {
        Log("RATE port {} {}: {} packets, {} bytes, {} to {} bytes each, in {:.2f} s", key.first,
            key.second ? "out" : "in", c.packets, c.bytes, c.smallest, c.largest, elapsed);
      }
      c = Count{.ever = c.ever};
    }
    second = clock::now();
  }
  Count& c = counts[{local_port, out}];
  ++c.packets;
  c.bytes += size;
  c.smallest = std::min(c.smallest, size);
  c.largest = std::max(c.largest, size);
  if (++c.ever > 10 && c.packets > 4) {
    return;
  }
  Log("{} port {} {} {} port {}, {} bytes: {}", out ? "SENT from" : "GOT on", local_port,
      out ? "to" : "from", AddressText(address), port, size,
      Hex(data, c.ever <= 10 ? size : std::min<size_t>(size, 16)));
}

void AddPending(PendingReceive pending) {
  Receiver& receiver = TheReceiver();
  std::lock_guard<std::mutex> lock(receiver.mutex);
  // A block that is waiting already is the same request asked for again.
  receiver.pending.remove_if(
      [&](const PendingReceive& p) { return p.overlapped == pending.overlapped; });
  receiver.pending.push_back(std::move(pending));
  if (!receiver.running) {
    receiver.running = true;
    std::thread([&receiver] { receiver.Run(); }).detach();
  }
  receiver.wake.notify_one();
}

void CancelPending(uint32_t socket_handle) {
  Receiver& receiver = TheReceiver();
  std::lock_guard<std::mutex> lock(receiver.mutex);
  for (auto it = receiver.pending.begin(); it != receiver.pending.end();) {
    if (it->socket_handle == socket_handle) {
      it->cancel();
      it = receiver.pending.erase(it);
    } else {
      ++it;
    }
  }
}

bool IsPending(uint32_t overlapped) {
  Receiver& receiver = TheReceiver();
  std::lock_guard<std::mutex> lock(receiver.mutex);
  return std::any_of(receiver.pending.begin(), receiver.pending.end(),
                     [&](const PendingReceive& p) { return p.overlapped == overlapped; });
}

}  // namespace rex::system::lan
