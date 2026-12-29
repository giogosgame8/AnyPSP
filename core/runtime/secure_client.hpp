#pragma once

#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace anypsp {

/// The client's side of an encrypted connection (TLS), done by the computer's own library. It checks that the
/// server's certificate is valid for `host` and trusted by this computer. Whoever uses it moves the bytes:
/// what lands in `to_send` goes to the server, and what comes from there goes to receive().
class SecureClient {
public:
    enum class State { Greeting, Ready, Closed, Failed };

    /// Nothing where AnyPSP has no such library to use (everywhere but on Windows).
    static std::unique_ptr<SecureClient> create(const std::string& host);
    virtual ~SecureClient() = default;

    virtual State state() const = 0;
    /// The first message to the server.
    virtual void begin(std::vector<uint8_t>& to_send) = 0;
    /// `received` can be a part of a message, or several. Adds to `plain` and `to_send`.
    virtual void receive(std::span<const uint8_t> received, std::vector<uint8_t>& plain, std::vector<uint8_t>& to_send) = 0;
    /// Only when Ready. False when it failed.
    virtual bool encrypt(std::span<const uint8_t> plain, std::vector<uint8_t>& to_send) = 0;
};

} // namespace anypsp
