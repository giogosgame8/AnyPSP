#include "runtime/secure_client.hpp"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#define SECURITY_WIN32
#define SCHANNEL_USE_BLACKLISTS
#include <windows.h>
// After windows.h
#include <subauth.h>
#include <schannel.h>
#include <security.h>

#ifdef _MSC_VER
#pragma comment(lib, "secur32.lib")
#endif

#include <algorithm>
#include <array>
#include <cstring>
#endif

namespace anypsp {

#ifdef _WIN32
namespace {

constexpr unsigned long kFlags = ISC_REQ_CONFIDENTIALITY | ISC_REQ_INTEGRITY | ISC_REQ_REPLAY_DETECT | ISC_REQ_SEQUENCE_DETECT |
                                 ISC_REQ_STREAM | ISC_REQ_ALLOCATE_MEMORY | ISC_REQ_USE_SUPPLIED_CREDS;
constexpr size_t kMostWaiting = 256u * 1024u; // far more than one message

class WindowsSecureClient final : public SecureClient {
public:
    explicit WindowsSecureClient(const std::string& host) : m_host(host.begin(), host.end()) {
        SCH_CREDENTIALS wanted{};
        wanted.dwVersion = SCH_CREDENTIALS_VERSION;
        wanted.dwFlags = SCH_USE_STRONG_CRYPTO | SCH_CRED_AUTO_CRED_VALIDATION | SCH_CRED_NO_DEFAULT_CREDS;
        std::wstring package = UNISP_NAME_W;
        m_has_credentials = AcquireCredentialsHandleW(nullptr, package.data(), SECPKG_CRED_OUTBOUND, nullptr, &wanted, nullptr, nullptr,
                                                      &m_credentials, nullptr) == SEC_E_OK;
        if (!m_has_credentials) m_state = State::Failed;
    }
    ~WindowsSecureClient() override {
        if (m_has_context) DeleteSecurityContext(&m_context);
        if (m_has_credentials) FreeCredentialsHandle(&m_credentials);
    }
    WindowsSecureClient(const WindowsSecureClient&) = delete;
    WindowsSecureClient& operator=(const WindowsSecureClient&) = delete;

    State state() const override { return m_state; }

    void begin(std::vector<uint8_t>& to_send) override {
        if (m_state == State::Greeting && !m_has_context) greet(to_send);
    }

    void receive(std::span<const uint8_t> received, std::vector<uint8_t>& plain, std::vector<uint8_t>& to_send) override {
        m_waiting.insert(m_waiting.end(), received.begin(), received.end());
        while (!m_waiting.empty() && (m_state == State::Greeting || m_state == State::Ready)) {
            if (!(m_state == State::Greeting ? greet(to_send) : decrypt(plain, to_send))) break;
        }
        if (m_waiting.size() > kMostWaiting) m_state = State::Failed;
    }

    bool encrypt(std::span<const uint8_t> plain, std::vector<uint8_t>& to_send) override {
        while (m_state == State::Ready && !plain.empty()) {
            const size_t size = std::min<size_t>(plain.size(), m_sizes.cbMaximumMessage);
            std::vector<uint8_t> message(m_sizes.cbHeader + size + m_sizes.cbTrailer);
            std::memcpy(message.data() + m_sizes.cbHeader, plain.data(), size);
            std::array<SecBuffer, 4> parts{{{m_sizes.cbHeader, SECBUFFER_STREAM_HEADER, message.data()},
                                            {static_cast<unsigned long>(size), SECBUFFER_DATA, message.data() + m_sizes.cbHeader},
                                            {m_sizes.cbTrailer, SECBUFFER_STREAM_TRAILER, message.data() + m_sizes.cbHeader + size},
                                            {0, SECBUFFER_EMPTY, nullptr}}};
            SecBufferDesc all{SECBUFFER_VERSION, static_cast<unsigned long>(parts.size()), parts.data()};
            if (EncryptMessage(&m_context, 0, &all, 0) != SEC_E_OK) {
                m_state = State::Failed;
                break;
            }
            const size_t whole = size_t{parts[0].cbBuffer} + parts[1].cbBuffer + parts[2].cbBuffer;
            to_send.insert(to_send.end(), message.begin(), message.begin() + static_cast<std::ptrdiff_t>(whole));
            plain = plain.subspan(size);
        }
        return m_state == State::Ready;
    }

private:
    /// Keeps only the last `size` bytes of what is waiting.
    void keep(size_t size) { m_waiting.erase(m_waiting.begin(), m_waiting.end() - static_cast<std::ptrdiff_t>(std::min(size, m_waiting.size()))); }

    /// One step of agreeing on keys. False when more has to arrive first, or at the end.
    bool greet(std::vector<uint8_t>& to_send) {
        std::array<SecBuffer, 2> in{{{static_cast<unsigned long>(m_waiting.size()), SECBUFFER_TOKEN, m_waiting.data()},
                                     {0, SECBUFFER_EMPTY, nullptr}}};
        SecBufferDesc all_in{SECBUFFER_VERSION, static_cast<unsigned long>(in.size()), in.data()};
        std::array<SecBuffer, 2> out{{{0, SECBUFFER_TOKEN, nullptr}, {0, SECBUFFER_ALERT, nullptr}}};
        SecBufferDesc all_out{SECBUFFER_VERSION, static_cast<unsigned long>(out.size()), out.data()};
        unsigned long got = 0;
        const SECURITY_STATUS status =
            InitializeSecurityContextW(&m_credentials, m_has_context ? &m_context : nullptr, m_host.data(), kFlags, 0, 0,
                                       m_has_context ? &all_in : nullptr, 0, &m_context, &all_out, &got, nullptr);
        if (status == SEC_E_INCOMPLETE_MESSAGE) return false;
        if (SUCCEEDED(status)) m_has_context = true;
        for (const SecBuffer& part : out) {
            if (part.pvBuffer == nullptr) continue;
            const auto* bytes = static_cast<const uint8_t*>(part.pvBuffer);
            to_send.insert(to_send.end(), bytes, bytes + part.cbBuffer);
            FreeContextBuffer(part.pvBuffer);
        }
        const bool more = in[1].BufferType == SECBUFFER_EXTRA && in[1].cbBuffer != 0;
        keep(more ? in[1].cbBuffer : 0u);
        if (status == SEC_E_OK) {
            m_state = QueryContextAttributesW(&m_context, SECPKG_ATTR_STREAM_SIZES, &m_sizes) == SEC_E_OK ? State::Ready : State::Failed;
        } else if (status != SEC_I_CONTINUE_NEEDED) {
            m_state = State::Failed; // also when the server wants to know who we are
        }
        return more;
    }

    bool decrypt(std::vector<uint8_t>& plain, std::vector<uint8_t>& to_send) {
        std::array<SecBuffer, 4> parts{};
        parts[0] = {static_cast<unsigned long>(m_waiting.size()), SECBUFFER_DATA, m_waiting.data()};
        SecBufferDesc all{SECBUFFER_VERSION, static_cast<unsigned long>(parts.size()), parts.data()};
        const SECURITY_STATUS status = DecryptMessage(&m_context, &all, 0, nullptr);
        if (status == SEC_E_INCOMPLETE_MESSAGE) return false;
        size_t left = 0;
        for (const SecBuffer& part : parts) {
            if (part.BufferType == SECBUFFER_EXTRA) left = part.cbBuffer;
            if (part.BufferType != SECBUFFER_DATA || part.cbBuffer == 0 || status != SEC_E_OK) continue;
            const auto* bytes = static_cast<const uint8_t*>(part.pvBuffer);
            plain.insert(plain.end(), bytes, bytes + part.cbBuffer);
        }
        if (status == SEC_E_OK) {
            keep(left);
            return left != 0;
        }
        keep(left);
        if (status == SEC_I_RENEGOTIATE) { // TLS 1.3 also sends new keys and tickets this way
            m_state = State::Greeting;
            return greet(to_send);
        }
        m_state = status == SEC_I_CONTEXT_EXPIRED ? State::Closed : State::Failed;
        return false;
    }

    std::wstring m_host;
    State m_state = State::Greeting;
    CredHandle m_credentials{};
    CtxtHandle m_context{};
    bool m_has_credentials = false, m_has_context = false;
    SecPkgContext_StreamSizes m_sizes{};
    std::vector<uint8_t> m_waiting; // arrived, not used yet
};

} // namespace

std::unique_ptr<SecureClient> SecureClient::create(const std::string& host) { return std::make_unique<WindowsSecureClient>(host); }
#else
std::unique_ptr<SecureClient> SecureClient::create(const std::string&) { return nullptr; }
#endif

} // namespace anypsp
