/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2013 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 *
 * @modified    Tom Clay, 2026 - Adapted for ReXGlue runtime
 */

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <utility>
#include <vector>

#include <rex/cvar.h>
#include <rex/logging.h>
#include <rex/kernel/xam/module.h>
#include <rex/platform.h>
#include <rex/system/kernel_state.h>
#include <rex/system/lan.h>
#include <rex/system/xsocket.h>
// #include <rex/system/xnet.h>

#include <rex/net/socket.h>

// Standard socket types used by Xbox API emulation
#if REX_PLATFORM_WIN32
#include <WinSock2.h>

#include <WS2tcpip.h>
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/ip.h>
#include <sys/socket.h>
#endif

REXCVAR_DEFINE_BOOL(net_bind_loopback_only, true, "Network",
                    "Redirect wildcard (INADDR_ANY) socket binds to loopback so "
                    "single-player titles don't trip the OS firewall prompt "
                    "(these recompilations don't use Xbox LIVE networking)");

namespace rex::system {

XSocket::XSocket(KernelState* kernel_state) : XObject(kernel_state, kObjectType) {}

XSocket::XSocket(KernelState* kernel_state, uint64_t native_handle)
    : XObject(kernel_state, kObjectType), native_handle_(native_handle) {}

XSocket::~XSocket() {
  Close();
}

X_STATUS XSocket::Initialize(AddressFamily af, Type type, Protocol proto) {
  af_ = af;
  type_ = type;
  proto_ = proto;

  if (proto == Protocol::X_IPPROTO_VDP) {
    // VDP is a layer on top of UDP.
    proto = Protocol::X_IPPROTO_UDP;
  }

  native_handle_ = socket(af, type, proto);
  if (native_handle_ == -1) {
    return X_STATUS_UNSUCCESSFUL;
  }

  if (type == Type::X_SOCK_DGRAM) {
    lan_ = lan::Current();
    if (lan_) {
      lan::SocketOpened();
    }
  }

  return X_STATUS_SUCCESS;
}

X_STATUS XSocket::Close() {
  if (lan_broadcast_handle_ != uint64_t(-1)) {
    rex::net::socket_close(lan_broadcast_handle_);
    lan_broadcast_handle_ = -1;
  }
  if (std::exchange(lan_, nullptr)) {
    lan::SocketClosed();
  }
  int ret = rex::net::socket_close(native_handle_);
  if (ret != 0) {
    return X_STATUS_UNSUCCESSFUL;
  }

  return X_STATUS_SUCCESS;
}

X_STATUS XSocket::SetOption(uint32_t level, uint32_t optname, void* optval_ptr, uint32_t optlen) {
  if (level == 0xFFFF && (optname == 0x5801 || optname == 0x5802)) {
    // Disable socket encryption
    secure_ = false;
    return X_STATUS_SUCCESS;
  }

  if (lan_ && level == 0xFFFF && optname == 0x0020) {
    // SO_BROADCAST. Titles pass one byte; the host wants an int, and its own numbers
    // for the level and the option.
    int on = 0;
    for (uint32_t i = 0; i < std::min<uint32_t>(optlen, 4); ++i) {
      on |= static_cast<uint8_t*>(optval_ptr)[i];
    }
    if (setsockopt(native_handle_, SOL_SOCKET, SO_BROADCAST, (char*)&on, sizeof(on)) < 0) {
      return X_STATUS_UNSUCCESSFUL;
    }
    broadcast_socket_ = on != 0;
    return X_STATUS_SUCCESS;
  }

  int ret = setsockopt(native_handle_, level, optname, (char*)optval_ptr, optlen);
  if (ret < 0) {
    // TODO: WSAGetLastError()
    return X_STATUS_UNSUCCESSFUL;
  }

  // SO_BROADCAST
  if (level == 0xFFFF && optname == 0x0020) {
    broadcast_socket_ = true;
  }

  return X_STATUS_SUCCESS;
}

X_STATUS XSocket::IOControl(uint32_t cmd, uint8_t* arg_ptr) {
  int ret = rex::net::socket_ioctl(native_handle_, cmd, arg_ptr);
  if (ret < 0) {
    // TODO: Get last error
    return X_STATUS_UNSUCCESSFUL;
  }

  return X_STATUS_SUCCESS;
}

X_STATUS XSocket::Connect(N_XSOCKADDR* name, int name_len) {
  int ret = connect(native_handle_, (sockaddr*)name, name_len);
  if (ret < 0) {
    return X_STATUS_UNSUCCESSFUL;
  }

  return X_STATUS_SUCCESS;
}

X_STATUS XSocket::Bind(N_XSOCKADDR_IN* name, int name_len) {
  if (lan_) {
    return LanBind(name->sin_port);
  }

  sockaddr* bind_addr = (sockaddr*)name;
  int bind_len = name_len;

#if REX_PLATFORM_WIN32
  // These titles are single-player only (no Xbox LIVE), but their netcode binds
  // a fixed listening port on INADDR_ANY, which makes Windows pop the Defender
  // Firewall "allow access" dialog on first launch. Redirect a wildcard bind to
  // loopback: the bind still succeeds (the title's network state machine needs
  // it) but no externally-visible listener exists, so Windows never prompts. No
  // real peers exist, so this is behavior-preserving for single-player.
  sockaddr_in loopback{};
  if (REXCVAR_GET(net_bind_loopback_only) && name_len >= static_cast<int>(sizeof(sockaddr_in))) {
    std::memcpy(&loopback, name, sizeof(loopback));
    if (loopback.sin_addr.s_addr == htonl(INADDR_ANY)) {
      loopback.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
      bind_addr = (sockaddr*)&loopback;
      bind_len = sizeof(loopback);
    }
  }
#endif

  int ret = bind(native_handle_, bind_addr, bind_len);

#if !REX_PLATFORM_WIN32
  // On Linux/macOS, binding to a privileged port (<1024) requires elevated
  // privileges and fails with EACCES, whereas Xbox/Windows winsock binds it
  // freely. Titles (e.g. RakNet-based netcode) bind fixed low ports; a failed
  // bind leaves the socket unbound and the title's network state machine hangs
  // forever waiting to receive. Retry on an ephemeral port so the bind
  // succeeds - no traffic depends on the exact host port for single-player.
  // NOTE: N_XSOCKADDR_IN::sin_port already reads back in host byte order, so
  // do NOT ntohs() it here.
  if (ret < 0) {
    uint16_t host_port = name->sin_port;
    if (host_port != 0 && host_port < 1024) {
      sockaddr_in retry{};
      std::memcpy(&retry, name, sizeof(retry));  // preserve family + address
      retry.sin_port = 0;                        // kernel-assigned ephemeral
      ret = bind(native_handle_, (sockaddr*)&retry, sizeof(retry));
      if (ret == 0) {
        // The title polls this socket and relies on the recv returning when no
        // peer answers (its own no-peer timeout then advances boot). On a
        // blocking socket that recv never returns and the title hangs, so make
        // the socket non-blocking. (Titles set non-blocking via a Winsock
        // FIONBIO ioctl whose code differs from POSIX; some never set it at all
        // and depend on Windows recv semantics.)
        int flags = fcntl(native_handle_, F_GETFL, 0);
        if (flags >= 0) {
          fcntl(native_handle_, F_SETFL, flags | O_NONBLOCK);
        }
      }
    }
  }
#endif

  if (ret < 0) {
    return X_STATUS_UNSUCCESSFUL;
  }

  bound_ = true;
  bound_port_ = name->sin_port;

  return X_STATUS_SUCCESS;
}

X_STATUS XSocket::Listen(int backlog) {
  int ret = listen(native_handle_, backlog);
  if (ret < 0) {
    return X_STATUS_UNSUCCESSFUL;
  }

  return X_STATUS_SUCCESS;
}

object_ref<XSocket> XSocket::Accept(N_XSOCKADDR* name, int* name_len) {
  sockaddr n_sockaddr;
  socklen_t n_name_len = sizeof(sockaddr);
  uintptr_t ret = accept(native_handle_, &n_sockaddr, &n_name_len);
  if (ret == -1) {
    std::memset(name, 0, *name_len);
    *name_len = 0;
    return nullptr;
  }

  std::memcpy(name, &n_sockaddr, n_name_len);
  *name_len = n_name_len;

  // Create a kernel object to represent the new socket, and copy parameters
  // over.
  auto socket = object_ref<XSocket>(new XSocket(kernel_state_, ret));
  socket->af_ = af_;
  socket->type_ = type_;
  socket->proto_ = proto_;

  return socket;
}

int XSocket::Shutdown(int how) {
  return shutdown(native_handle_, how);
}

int XSocket::Recv(uint8_t* buf, uint32_t buf_len, uint32_t flags) {
  return recv(native_handle_, reinterpret_cast<char*>(buf), buf_len, flags);
}

int XSocket::RecvFrom(uint8_t* buf, uint32_t buf_len, uint32_t flags, N_XSOCKADDR_IN* from,
                      uint32_t* from_len) {
  // Pop from secure packets first
  // TODO(DrChat): Enable when I commit XNet
  /*
  {
    std::lock_guard<std::mutex> lock(incoming_packet_mutex_);
    if (incoming_packets_.size()) {
      packet* pkt = (packet*)incoming_packets_.front();
      int data_len = pkt->data_len;
      std::memcpy(buf, pkt->data, std::min((uint32_t)pkt->data_len, buf_len));

      from->sin_family = 2;
      from->sin_addr = pkt->src_ip;
      from->sin_port = pkt->src_port;

      incoming_packets_.pop();
      uint8_t* pkt_ui8 = (uint8_t*)pkt;
      delete[] pkt_ui8;

      return data_len;
    }
  }
  */

  if (lan_) {
    uint32_t address = 0;
    uint16_t port = 0;
    const int size = LanRecvFrom(buf, buf_len, &address, &port);
    if (from) {
      from->sin_family = size >= 0 ? X_AF_INET : 0;
      from->sin_addr = address;
      from->sin_port = port;
      std::memset(from->x_sin_zero, 0, sizeof(from->x_sin_zero));
    }
    if (from_len) {
      *from_len = sizeof(N_XSOCKADDR_IN);
    }
    return size;
  }

  // The host leaves this alone for a TCP socket and after an error.
  sockaddr_in nfrom{};
  socklen_t nfromlen = sizeof(sockaddr_in);
  int ret = recvfrom(native_handle_, reinterpret_cast<char*>(buf), buf_len, flags,
                     (sockaddr*)&nfrom, &nfromlen);
  if (from) {
    from->sin_family = nfrom.sin_family;
    from->sin_addr = ntohl(nfrom.sin_addr.s_addr);  // BE <- BE
    from->sin_port = ntohs(nfrom.sin_port);         // BE <- BE
    std::memset(from->x_sin_zero, 0, sizeof(from->x_sin_zero));
  }

  if (from_len) {
    *from_len = nfromlen;
  }

  return ret;
}

int XSocket::Send(const uint8_t* buf, uint32_t buf_len, uint32_t flags) {
  return send(native_handle_, reinterpret_cast<const char*>(buf), buf_len, flags);
}

int XSocket::SendTo(uint8_t* buf, uint32_t buf_len, uint32_t flags, N_XSOCKADDR_IN* to,
                    uint32_t to_len) {
  // Send 2 copies of the packet: One to XNet (for network security) and an
  // unencrypted copy for other Xenia hosts.
  // TODO(DrChat): Enable when I commit XNet.
  /*
  auto xam = kernel_state()->GetKernelModule<xam::XamModule>("xam.xex");
  auto xnet = xam->xnet();
  if (xnet) {
    xnet->SendPacket(this, to, buf, buf_len);
  }
  */

  if (lan_ && to) {
    return LanSendTo(buf, buf_len, to->sin_addr, to->sin_port);
  }

  sockaddr_in nto;
  if (to) {
    // The be<> fields read back in host order; the host's sockaddr_in wants
    // network order, as the guest's own bytes were.
    nto.sin_addr.s_addr = htonl(to->sin_addr);
    nto.sin_family = to->sin_family;
    nto.sin_port = htons(to->sin_port);
  }

  return sendto(native_handle_, reinterpret_cast<char*>(buf), buf_len, flags,
                to ? (sockaddr*)&nto : nullptr, to_len);
}

namespace {

int HostError() {
#if REX_PLATFORM_WIN32
  return WSAGetLastError();
#else
  return errno;
#endif
}

// For the caller, who asks for it after this one returned; the log must not lose it.
void SetHostError(int error) {
#if REX_PLATFORM_WIN32
  WSASetLastError(error);
#else
  errno = error;
#endif
}

#if REX_PLATFORM_WIN32
constexpr int kWouldBlock = WSAEWOULDBLOCK;
constexpr int kTooLong = WSAEMSGSIZE;
#else
constexpr int kWouldBlock = EWOULDBLOCK;
constexpr int kTooLong = EMSGSIZE;
#endif

sockaddr_in HostName(uint32_t address, uint16_t port) {
  sockaddr_in name{};
  name.sin_family = AF_INET;
  name.sin_addr.s_addr = htonl(address);
  name.sin_port = htons(port);
  return name;
}

}  // namespace

// This machine's own address and nothing else, and no other port when it is taken:
// the others would never find it.
X_STATUS XSocket::LanBind(uint16_t title_port) {
#if REX_PLATFORM_WIN32
  // Windows reports a packet that nobody took as an error (10054) of the next receive;
  // the console does not. SIO_UDP_CONNRESET off.
  DWORD off = 0, unused = 0;
  WSAIoctl(native_handle_, _WSAIOW(IOC_VENDOR, 12), &off, sizeof(off), nullptr, 0, &unused, nullptr,
           nullptr);
#endif
  const uint16_t port = lan_->ToWire(title_port);
  const sockaddr_in own = HostName(lan_->address, port);
  if (bind(native_handle_, (const sockaddr*)&own, sizeof(own)) < 0) {
    const int error = HostError();
    REXSYS_ERROR("network play: cannot listen on {} port {}, error {}",
                 lan::AddressText(lan_->address), port, error);
    lan::Log("cannot listen on {} port {}, error {}", lan::AddressText(lan_->address), port, error);
    SetHostError(error);
    return X_STATUS_UNSUCCESSFUL;
  }
  lan::Log("listening on {} port {} (the title's {})", lan::AddressText(lan_->address), port,
           title_port);
#if !REX_PLATFORM_WIN32
  if (lan_->broadcasting && title_port) {
    const sockaddr_in all = HostName(lan_->to.front(), port);
    const int second = socket(AF_INET, SOCK_DGRAM, 0);
    if (second >= 0 && bind(second, (const sockaddr*)&all, sizeof(all)) == 0) {
      lan_broadcast_handle_ = second;
    } else {
      REXSYS_WARN("network play: cannot listen for broadcasts on port {}, error {}", port, errno);
      if (second >= 0) {
        rex::net::socket_close(second);
      }
    }
  }
#endif
  bound_ = true;
  bound_port_ = title_port;
  return X_STATUS_SUCCESS;
}

int XSocket::LanSendTo(const uint8_t* buf, uint32_t buf_len, uint32_t to, uint16_t to_port) {
  uint8_t packet[lan::kHeaderSize + lan::kLargestPacket];
  if (buf_len > lan::kLargestPacket) {
    SetHostError(kTooLong);
    return -1;
  }
  lan::PutHeader(packet);
  std::memcpy(packet + lan::kHeaderSize, buf, buf_len);
  const int size = int(lan::kHeaderSize + buf_len);
  lan::LogPacket(true, bound_port_, to, to_port, buf, buf_len);
  const bool broadcast = to == 0xFFFFFFFF;
  if (!broadcast && !lan_->Allowed(to)) {
    // As a network that lost it: the address came from the title, or from a packet.
    lan::Log("  not sent: {} is not a machine this one plays with", lan::AddressText(to));
    return buf_len;
  }
  if (!bound_) {
    LanBind(0);  // or the host would open a port on every address for the answer
  }
  int error = 0;
  bool sent = false;
  for (uint32_t address : broadcast ? lan_->to : std::vector<uint32_t>{to}) {
    const sockaddr_in name = HostName(address, lan_->ToWire(to_port));
    if (sendto(native_handle_, (const char*)packet, size, 0, (const sockaddr*)&name,
               sizeof(name)) == size) {
      sent = true;
    } else {
      error = HostError();
      lan::Log("  sending to {} failed, error {}", lan::AddressText(address), error);
    }
  }
  if (error && !sent) {
    SetHostError(error);
    return -1;
  }
  return buf_len;
}

// The next packet that is for the title. Whatever else arrives is taken and dropped; so
// is a packet longer than the title's buffer, which the title could only misread.
int XSocket::LanRecvFrom(uint8_t* buf, uint32_t buf_len, uint32_t* from, uint16_t* from_port) {
  uint8_t packet[2048];
  // (An end to it, or somebody who sends without a pause would hold the title here.)
  for (int tries = 0; tries < 256; ++tries) {
    sockaddr_in name{};
    socklen_t name_len = sizeof(name);
    auto size =
        recvfrom(native_handle_, (char*)packet, sizeof(packet), 0, (sockaddr*)&name, &name_len);
    int error = size < 0 ? HostError() : 0;
#if REX_PLATFORM_WIN32
    if (error == WSAEMSGSIZE || error == WSAECONNRESET || error == WSAENETRESET) {
      continue;
    }
#else
    if (size < 0 && lan_broadcast_handle_ != uint64_t(-1)) {
      name_len = sizeof(name);
      size = recvfrom(int(lan_broadcast_handle_), packet, sizeof(packet), MSG_DONTWAIT,
                      (sockaddr*)&name, &name_len);
      error = size < 0 ? HostError() : 0;
    }
#endif
    if (size < 0) {
      SetHostError(error);
      return -1;
    }
    const uint32_t address = ntohl(name.sin_addr.s_addr);
    const lan::Arrived arrived = lan::Check(*lan_, bound_port_, address, packet, size_t(size));
    if (arrived == lan::Arrived::kOtherVersion) {
      // So that the other one learns it too: a packet with nothing in it but the header.
      uint8_t header[lan::kHeaderSize];
      lan::PutHeader(header);
      sendto(native_handle_, (const char*)header, sizeof(header), 0, (const sockaddr*)&name,
             sizeof(name));
    }
    if (arrived != lan::Arrived::kForTitle) {
      continue;
    }
    const size_t length = size_t(size) - lan::kHeaderSize;
    if (length > buf_len) {
      lan::Log("dropped {} bytes from {}: longer than the title's buffer of {}", length,
               lan::AddressText(address), buf_len);
      continue;
    }
    std::memcpy(buf, packet + lan::kHeaderSize, length);
    *from = address;
    *from_port = lan_->ToTitle(ntohs(name.sin_port));
    lan::LogPacket(false, bound_port_, address, *from_port, buf, length);
    return int(length);
  }
  SetHostError(kWouldBlock);
  return -1;
}

bool XSocket::QueuePacket(uint32_t src_ip, uint16_t src_port, const uint8_t* buf, size_t len) {
  packet* pkt = reinterpret_cast<packet*>(new uint8_t[sizeof(packet) + len]);
  pkt->src_ip = src_ip;
  pkt->src_port = src_port;

  pkt->data_len = (uint16_t)len;
  std::memcpy(pkt->data, buf, len);

  std::lock_guard<std::mutex> lock(incoming_packet_mutex_);
  incoming_packets_.push((uint8_t*)pkt);

  // TODO: Limit on number of incoming packets?
  return true;
}

}  // namespace rex::system
