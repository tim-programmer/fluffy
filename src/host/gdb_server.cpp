// SPDX-License-Identifier: Apache-2.0
//
// The transport for GdbSession: packets over TCP.
#include <arpa/inet.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <array>
#include <cerrno>
#include <cstring>

#include "host/gdb_session.hpp"

namespace fluffy {
namespace {

constexpr std::size_t kLongestPacket = 0x10000;
constexpr char kInterrupt = 0x03;

class Socket {
 public:
  explicit Socket(int handle) : handle_(handle) {}
  ~Socket() {
    if (handle_ >= 0) close(handle_);
  }
  Socket(const Socket&) = delete;
  Socket& operator=(const Socket&) = delete;
  [[nodiscard]] int get() const { return handle_; }

 private:
  int handle_;
};

class Connection {
 public:
  explicit Connection(int socket) : socket_(socket) {}

  // Returns false when the connection has closed.
  bool read(char& c) {
    if (next_ == received_.size() && fill(0) != Fill::Ok) return false;
    c = received_[next_++];
    return true;
  }

  // Whether GDB has asked to stop, without waiting. A lost connection counts too.
  bool interrupted() {
    pollfd waiting{.fd = socket_, .events = POLLIN, .revents = 0};
    if (poll(&waiting, 1, 0) > 0) {
      if ((waiting.revents & (POLLHUP | POLLERR | POLLNVAL)) != 0 && (waiting.revents & POLLIN) == 0) {
        return true;
      }
      if ((waiting.revents & POLLIN) != 0) {
        const Fill status = fill(MSG_DONTWAIT);
        if (status == Fill::Closed) return true;
      }
    }
    while (next_ < received_.size() && received_[next_] == '+') ++next_;  // Late acknowledgements.
    for (std::size_t i = next_; i < received_.size(); ++i) {
      if (received_[i] == kInterrupt) {
        received_.erase(i, 1);
        return true;
      }
    }
    return false;
  }

  bool send(std::string_view text) {
    while (!text.empty()) {
      const ssize_t sent = ::send(socket_, text.data(), text.size(), MSG_NOSIGNAL);
      if (sent < 0 && errno == EINTR) continue;
      if (sent <= 0) return false;
      text.remove_prefix(static_cast<std::size_t>(sent));
    }
    return true;
  }

 private:
  enum class Fill : std::uint8_t { Ok, WouldBlock, Closed };

  Fill fill(int flags) {
    if (next_ > 0) {
      received_.erase(0, next_);
      next_ = 0;
    }
    std::array<char, 4096> buffer{};
    ssize_t count = 0;
    do {
      count = recv(socket_, buffer.data(), buffer.size(), flags);
    } while (count < 0 && errno == EINTR);
    if (count < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) return Fill::WouldBlock;
    if (count <= 0) return Fill::Closed;
    received_.append(buffer.data(), static_cast<std::size_t>(count));
    return Fill::Ok;
  }

  int socket_;
  std::string received_;
  std::size_t next_ = 0;
};

std::string hex_byte(unsigned value) {
  constexpr std::string_view kDigits = "0123456789abcdef";
  return {kDigits[value >> 4 & 15], kDigits[value & 15]};
}

unsigned checksum(std::string_view text) {
  unsigned sum = 0;
  for (const char c : text) sum += static_cast<unsigned char>(c);
  return sum & 0xFF;
}

std::string frame(std::string_view reply) {
  std::string escaped;
  for (const char c : reply) {
    if (c == '$' || c == '#' || c == '}' || c == '*') {
      escaped.push_back('}');
      escaped.push_back(static_cast<char>(c ^ 0x20));
    } else {
      escaped.push_back(c);
    }
  }
  return "$" + escaped + "#" + hex_byte(checksum(escaped));
}

template <class Transport>
void converse(GdbSession& session, Transport& connection) {
  bool acknowledge = true;
  char c = 0;
  while (!session.finished() && connection.read(c)) {
    if (c != '$') continue;  // Acknowledgements, and interrupts while already stopped.
    std::string packet;
    while (connection.read(c) && c != '#' && packet.size() < kLongestPacket) packet.push_back(c);
    std::string sent(2, '\0');
    if (c != '#' || !connection.read(sent[0]) || !connection.read(sent[1])) return;
    if (acknowledge) {
      const auto lower = [](char ch) {
        return ch >= 'A' && ch <= 'F' ? static_cast<char>(ch + ('a' - 'A')) : ch;
      };
      const std::string normalized{lower(sent[0]), lower(sent[1])};
      const bool good = normalized == hex_byte(checksum(packet));
      if (!connection.send(good ? "+" : "-")) return;
      if (!good) continue;
    }
    const std::string reply = session.handle(packet, [&] { return connection.interrupted(); });
    if (packet == "QStartNoAckMode") acknowledge = false;
    if (!connection.send(frame(reply))) return;
  }
}

}  // namespace

// Exercise the same framing and packet handling as the socket transport.
std::string replay_gdb(GdbSession& session, std::string_view bytes) {
  struct Replay {
    std::string_view input;
    std::string output;

    bool read(char& c) {
      if (input.empty()) return false;
      c = input.front();
      input.remove_prefix(1);
      return true;
    }
    bool interrupted() const { return true; }
    bool send(std::string_view reply) {
      if (output.size() + reply.size() > kLongestPacket * 2) return false;
      output += reply;
      return true;
    }
  } replay{bytes, {}};
  converse(session, replay);
  return replay.output;
}

bool serve_gdb(GdbSession& session, std::uint16_t port,
               const std::function<void(std::uint16_t)>& listening, std::string& problem) {
  const auto failed = [&](std::string_view what) {
    problem = std::string(what) + ": " + std::strerror(errno);
    return false;
  };
  const Socket listener(socket(AF_INET, SOCK_STREAM, 0));
  if (listener.get() < 0) return failed("cannot create a socket");
  const int on = 1;
  setsockopt(listener.get(), SOL_SOCKET, SO_REUSEADDR, &on, sizeof on);
  sockaddr_in address{};
  address.sin_family = AF_INET;
  address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  address.sin_port = htons(port);
  socklen_t length = sizeof address;
  auto* generic = reinterpret_cast<sockaddr*>(&address);
  if (bind(listener.get(), generic, length) != 0 || listen(listener.get(), 1) != 0 ||
      getsockname(listener.get(), generic, &length) != 0) {
    return failed("cannot listen on port " + std::to_string(port));
  }
  listening(ntohs(address.sin_port));
  int accepted = -1;
  do {
    accepted = accept(listener.get(), nullptr, nullptr);
  } while (accepted < 0 && errno == EINTR);
  const Socket client(accepted);
  if (client.get() < 0) return failed("cannot accept a connection");
  setsockopt(client.get(), IPPROTO_TCP, TCP_NODELAY, &on, sizeof on);
  Connection connection(client.get());
  converse(session, connection);
  return true;
}

}  // namespace fluffy
