#include "libs/prx/sceHttp/http_text.hpp"

#include <algorithm>
#include <charconv>
#include <cstring>

namespace anypsp::prx::http {
namespace {

constexpr size_t kLongestHead = 256u * 1024u, kLongestLine = 8u * 1024u;

char lower(char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c; }

std::string_view trimmed(std::string_view text) {
    while (!text.empty() && (text.front() == ' ' || text.front() == '\t')) text.remove_prefix(1);
    while (!text.empty() && (text.back() == ' ' || text.back() == '\t' || text.back() == '\r')) text.remove_suffix(1);
    return text;
}

template <typename T>
std::optional<T> number(std::string_view text, int base = 10) {
    T value{};
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value, base);
    if (error != std::errc{} || end != text.data() + text.size()) return std::nullopt;
    return value;
}

/// Without "." and "..", as RFC 3986 describes it.
std::string clean_path(std::string_view path) {
    const size_t query = path.find('?');
    const std::string_view tail = query == path.npos ? std::string_view{} : path.substr(query);
    path = path.substr(0, query);
    std::vector<std::string_view> parts;
    bool folder = true;
    while (!path.empty()) {
        path.remove_prefix(1); // the slash
        const size_t end = std::min(path.find('/'), path.size());
        const std::string_view part = path.substr(0, end);
        path.remove_prefix(end);
        folder = part == "." || part == "..";
        if (part == ".." && !parts.empty()) parts.pop_back();
        if (!folder) parts.push_back(part);
    }
    std::string result;
    for (const auto part : parts) result.append("/").append(part);
    if (folder) result += '/';
    return result.append(tail);
}

} // namespace

bool same_name(std::string_view a, std::string_view b) {
    return std::equal(a.begin(), a.end(), b.begin(), b.end(), [](char x, char y) { return lower(x) == lower(y); });
}

bool contains(const Headers& headers, std::string_view name) {
    return std::any_of(headers.begin(), headers.end(), [&](const Header& h) { return same_name(h.name, name); });
}

std::optional<Url> parse_url(std::string_view text) {
    Url url;
    const size_t colon = text.find("://");
    if (colon == text.npos) return std::nullopt;
    for (const char c : text.substr(0, colon)) url.scheme += lower(c);
    if (url.scheme != "http" && url.scheme != "https") return std::nullopt;
    text.remove_prefix(colon + 3);
    text = text.substr(0, text.find('#'));

    const size_t end = std::min(text.find_first_of("/?"), text.size());
    std::string_view place = text.substr(0, end);
    if (const size_t at = place.rfind('@'); at != place.npos) place.remove_prefix(at + 1); // a name to log in with
    url.port = url.scheme == "https" ? uint16_t{443} : uint16_t{80};
    if (const size_t port = place.rfind(':'); port != place.npos) {
        if (port + 1 != place.size()) {
            const auto value = number<uint16_t>(place.substr(port + 1));
            if (!value || *value == 0) return std::nullopt;
            url.port = *value;
        }
        place = place.substr(0, port);
    }
    if (place.empty()) return std::nullopt;
    url.host = place;
    url.path = text.substr(end);
    if (url.path.empty() || url.path[0] == '?') url.path.insert(0, 1, '/');
    // Characters that would end the line of a request must not get into it.
    const auto unfit = [](char c) { return static_cast<unsigned char>(c) <= ' ' || c == 0x7f; };
    if (std::any_of(url.host.begin(), url.host.end(), unfit) || std::any_of(url.path.begin(), url.path.end(), unfit))
        return std::nullopt;
    return url;
}

std::optional<Url> follow_url(const Url& base, std::string_view link) {
    link = link.substr(0, link.find('#'));
    if (link.starts_with("//")) return parse_url(base.scheme + ":" + std::string(link));
    if (link.substr(0, link.find_first_of("/?")).find(':') != link.npos) return parse_url(link);
    const std::string_view file = std::string_view(base.path).substr(0, base.path.find('?'));
    std::string path(link);
    if (link.empty()) path = base.path;
    else if (link[0] == '?') path.insert(0, file);
    else if (link[0] != '/') path.insert(0, file.substr(0, file.rfind('/') + 1));
    Url url = base;
    url.path = clean_path(path);
    return parse_url(to_text(url));
}

std::string to_text(const Url& url) {
    std::string text = url.scheme + "://" + url.host;
    if (url.port != (url.scheme == "https" ? 443 : 80)) text += ":" + std::to_string(url.port);
    return text + url.path;
}

std::string request_text(std::string_view method, std::string_view target, bool version_1_1, const Headers& headers) {
    std::string text(method);
    text.append(" ").append(target).append(version_1_1 ? " HTTP/1.1\r\n" : " HTTP/1.0\r\n");
    for (const Header& h : headers) text.append(h.name).append(": ").append(h.value).append("\r\n");
    return text.append("\r\n");
}

std::optional<std::string> basic_realm(std::string_view challenge) {
    constexpr std::string_view kScheme = "Basic ", kRealm = "realm=";
    if (challenge.size() < kScheme.size() || !same_name(challenge.substr(0, kScheme.size()), kScheme)) return std::nullopt;
    std::string_view rest = challenge.substr(kScheme.size());
    for (; rest.size() >= kRealm.size(); rest.remove_prefix(1)) {
        if (!same_name(rest.substr(0, kRealm.size()), kRealm)) continue;
        rest.remove_prefix(kRealm.size());
        if (!rest.starts_with('"')) return std::string(trimmed(rest.substr(0, rest.find(','))));
        std::string realm;
        for (size_t i = 1; i < rest.size() && rest[i] != '"'; ++i) {
            if (rest[i] == '\\' && i + 1 < rest.size()) ++i;
            realm += rest[i];
        }
        return realm;
    }
    return std::string{};
}

std::string basic_credentials(const std::string& name, const std::string& password) {
    constexpr char kDigits[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    const std::string plain = name + ":" + password;
    std::string result = "Basic ";
    for (size_t i = 0; i < plain.size(); i += 3) {
        uint32_t bits = 0;
        for (size_t j = 0; j < 3; ++j) bits = bits << 8 | (i + j < plain.size() ? static_cast<uint8_t>(plain[i + j]) : 0u);
        for (size_t j = 0; j < 4; ++j) result += i + j <= plain.size() ? kDigits[bits >> (18 - j * 6) & 63u] : '=';
    }
    return result;
}

bool Response::connection_stays() const {
    if (m_part != Part::Complete || m_until_end || !m_text.empty()) return false;
    const auto wish = header("Connection");
    return wish ? same_name(*wish, "keep-alive") : m_head.starts_with("HTTP/1.1");
}

void Response::receive(std::span<const uint8_t> data) {
    m_text.append(reinterpret_cast<const char*>(data.data()), data.size());
    while (step()) {}
}

void Response::end() {
    while (step()) {}
    if (m_part == Part::UntilEnd) m_part = Part::Complete;
    else if (m_part != Part::Complete) m_part = Part::Bad;
}

std::optional<std::string> Response::line() {
    const size_t end = m_text.find('\n');
    if (end == m_text.npos) {
        if (m_text.size() > kLongestLine) m_part = Part::Bad;
        return std::nullopt;
    }
    std::string result(trimmed(std::string_view(m_text).substr(0, end)));
    m_text.erase(0, end + 1);
    return result;
}

bool Response::step() {
    switch (m_part) {
    case Part::Head: {
        // The empty line. Some servers leave out the carriage returns.
        const size_t full = m_text.find("\r\n\r\n"), bare = m_text.find("\n\n");
        const size_t end = std::min(full == m_text.npos ? full : full + 4, bare == m_text.npos ? bare : bare + 2);
        if (end == m_text.npos) {
            if (m_text.size() > kLongestHead) m_part = Part::Bad;
            return false;
        }
        m_head = m_text.substr(0, end);
        m_text.erase(0, end);
        read_head();
        return true;
    }
    case Part::Counted:
    case Part::Chunk: {
        const auto here = static_cast<size_t>(std::min<uint64_t>(m_left, m_text.size()));
        m_content.append(m_text, 0, here);
        m_text.erase(0, here);
        m_left -= here;
        if (m_left != 0) return false;
        m_part = m_part == Part::Chunk ? Part::ChunkEnd : Part::Complete;
        return true;
    }
    case Part::UntilEnd:
        m_content += m_text;
        m_text.clear();
        return false;
    case Part::ChunkSize: {
        const auto text = line();
        if (!text) return false;
        const auto size = number<uint64_t>(trimmed(std::string_view(*text).substr(0, text->find(';'))), 16);
        m_left = size.value_or(0);
        m_part = !size ? Part::Bad : m_left == 0 ? Part::Trailer : Part::Chunk;
        return true;
    }
    case Part::ChunkEnd: {
        const auto text = line();
        if (text) m_part = text->empty() ? Part::ChunkSize : Part::Bad;
        return text.has_value();
    }
    case Part::Trailer: {
        const auto text = line();
        if (text && text->empty()) m_part = Part::Complete;
        return text.has_value();
    }
    case Part::Complete:
    case Part::Bad: return false;
    }
    return false;
}

void Response::read_head() {
    m_headers.clear();
    m_length.reset();
    std::string_view rest = m_head;
    const auto next = [&] {
        const size_t end = rest.find('\n');
        const std::string_view text = trimmed(rest.substr(0, end));
        rest.remove_prefix(end + 1);
        return text;
    };
    const std::string_view start = next();
    const size_t space = start.find(' ');
    const auto status = space == start.npos ? std::nullopt : number<int>(start.substr(space + 1, 3));
    if (!start.starts_with("HTTP/") || !status || *status < 100 || *status > 999) { m_part = Part::Bad; return; }
    while (!rest.empty()) {
        const std::string_view text = next();
        const size_t colon = text.find(':');
        if (colon != text.npos) m_headers.push_back({std::string(trimmed(text.substr(0, colon))), std::string(trimmed(text.substr(colon + 1)))});
    }
    if (*status < 200) return; // "wait a moment": the real response follows
    m_status = *status;

    const auto coding = header("Transfer-Encoding");
    const bool chunked = coding && !same_name(*coding, "identity");
    if (const auto length = header("Content-Length"); length && !chunked) {
        m_length = number<uint64_t>(*length);
        if (!m_length) { m_part = Part::Bad; return; }
    }
    m_left = m_length.value_or(0);
    if (m_head_only || m_status == 204 || m_status == 304) m_part = Part::Complete;
    else if (chunked) m_part = same_name(*coding, "chunked") ? Part::ChunkSize : Part::Bad;
    else m_part = m_length ? Part::Counted : Part::UntilEnd;
    m_until_end = m_part == Part::UntilEnd;
}

std::optional<std::string> Response::header(std::string_view name) const {
    const auto it = std::find_if(m_headers.begin(), m_headers.end(), [&](const Header& h) { return same_name(h.name, name); });
    return it != m_headers.end() ? std::optional(it->value) : std::nullopt;
}

size_t Response::take(std::span<uint8_t> to) {
    const size_t size = std::min(to.size(), available());
    if (size != 0) std::memcpy(to.data(), m_content.data() + m_taken, size);
    m_taken += size;
    if (m_taken == m_content.size()) m_content.clear(), m_taken = 0;
    return size;
}

} // namespace anypsp::prx::http
