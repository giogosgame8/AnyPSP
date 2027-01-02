#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// The text of HTTP (RFC 9110 and 9112): addresses, requests and responses. Nothing here knows about
// the PSP or the network.

namespace anypsp::prx::http {

struct Url {
    std::string scheme, host, path; // the path with its query, at least "/"
    uint16_t port = 80;
    bool operator==(const Url&) const = default;
};
/// Only for http and https.
std::optional<Url> parse_url(std::string_view text);
/// Where a link on the page `base` leads to.
std::optional<Url> follow_url(const Url& base, std::string_view link);
std::string to_text(const Url& url);

bool same_name(std::string_view a, std::string_view b); // capitals do not matter

struct Header {
    std::string name, value;
};
using Headers = std::vector<Header>;
bool contains(const Headers& headers, std::string_view name);

/// The start line and the headers. `target` is the path, or the whole address for a proxy.
std::string request_text(std::string_view method, std::string_view target, bool version_1_1, const Headers& headers);

/// For which part of a server it wants a name and a password, from the value of a `WWW-Authenticate` header. Nothing
/// when it wants them in another way than plainly ("Basic", RFC 7617).
std::optional<std::string> basic_realm(std::string_view challenge);
/// The value of the `Authorization` header that answers it.
std::string basic_credentials(const std::string& name, const std::string& password);

/// A response, which arrives in pieces of any size.
class Response {
public:
    /// A `head_only` response has no content, whatever its headers say.
    explicit Response(bool head_only = false) : m_head_only(head_only) {}

    void receive(std::span<const uint8_t> data);
    /// The server sends no more.
    void end();

    bool bad() const { return m_part == Part::Bad; }
    bool has_head() const { return m_status != 0; }
    /// All of the content has arrived.
    bool complete() const { return m_part == Part::Complete; }

    /// Whether the connection can take another request: both sides know where this response ended, and the server stays.
    bool connection_stays() const;

    int status() const { return m_status; }
    /// The start line and the headers, up to the empty line.
    const std::string& head() const { return m_head; }
    std::optional<std::string> header(std::string_view name) const;
    const Headers& headers() const { return m_headers; }
    /// What the server said.
    std::optional<uint64_t> content_length() const { return m_length; }

    /// Content that has arrived and was not taken yet.
    size_t available() const { return m_content.size() - m_taken; }
    size_t take(std::span<uint8_t> to);

private:
    enum class Part { Head, Counted, UntilEnd, ChunkSize, Chunk, ChunkEnd, Trailer, Complete, Bad };

    void read_head();
    /// Uses up some of the text that is there. False when more has to arrive first.
    bool step();
    std::optional<std::string> line();

    bool m_head_only;
    Part m_part = Part::Head;
    int m_status = 0;
    bool m_until_end = false; // only the end of the connection ends the content
    std::string m_text; // not understood yet
    std::string m_head;
    Headers m_headers;
    std::optional<uint64_t> m_length;
    uint64_t m_left = 0; // of the content or the chunk
    std::string m_content;
    size_t m_taken = 0;
};

} // namespace anypsp::prx::http
