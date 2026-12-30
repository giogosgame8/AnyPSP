#include "libs/prx/sceHttp/http_cookies.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <chrono>
#include <optional>

namespace anypsp::prx::http {
namespace {

constexpr size_t kMostCookies = 300, kLongestCookie = 4096; // the least that the RFC wants: 50 of each server, and this length

std::string_view trimmed(std::string_view text) {
    const size_t first = text.find_first_not_of(" \t");
    if (first == std::string_view::npos) return {};
    return text.substr(first, text.find_last_not_of(" \t") - first + 1u);
}
std::string lower(std::string_view text) {
    std::string result(text);
    std::transform(result.begin(), result.end(), result.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return result;
}
template <typename Number> std::optional<Number> number(std::string_view text) {
    Number value = 0;
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
    if (error != std::errc{} || end != text.data() + text.size()) return std::nullopt;
    return value;
}
/// Takes the text up to `end` off the front.
std::string_view take_part(std::string_view& text, char end) {
    const size_t at = text.find(end);
    const std::string_view part = text.substr(0, at);
    text = at == std::string_view::npos ? std::string_view{} : text.substr(at + 1u);
    return part;
}

bool is_address(std::string_view host) { return host.find_first_not_of("0123456789.") == std::string_view::npos; }
bool belongs_to(std::string_view host, std::string_view domain) {
    if (host == domain) return true;
    return !is_address(host) && host.size() > domain.size() && host.ends_with(domain) && host[host.size() - domain.size() - 1u] == '.';
}
std::string_view path_only(std::string_view path) { return path.substr(0, path.find('?')); }
std::string default_path(const Url& url) {
    const std::string_view path = path_only(url.path);
    const size_t last = path.rfind('/');
    return last == 0 || last == std::string_view::npos ? "/" : std::string(path.substr(0, last));
}
bool lies_in(std::string_view path, std::string_view folder) {
    return path.starts_with(folder) && (path.size() == folder.size() || folder.ends_with('/') || path[folder.size()] == '/');
}

} // namespace

int64_t parse_cookie_date(std::string_view text) {
    constexpr std::string_view kMonths = "janfebmaraprmayjunjulaugsepoctnovdec";
    std::optional<int> day, month, year;
    std::optional<std::array<int, 3>> time;
    while (!text.empty()) {
        const size_t end = text.find_first_of(" ,-\t");
        const std::string part = lower(text.substr(0, end));
        text = end == std::string_view::npos ? std::string_view{} : text.substr(end + 1u);
        if (!time && std::count(part.begin(), part.end(), ':') == 2) {
            std::string_view rest = part;
            const auto h = number<int>(take_part(rest, ':')), m = number<int>(take_part(rest, ':')), s = number<int>(rest);
            if (h && m && s) time = {*h, *m, *s};
        } else if (const auto value = number<int>(part)) {
            if (!day && part.size() <= 2) day = value;
            else if (!year && (part.size() == 2 || part.size() == 4))
                year = part.size() == 4 ? *value : *value + (*value >= 70 ? 1900 : 2000);
        } else if (!month && part.size() >= 3) {
            const size_t at = kMonths.find(std::string_view(part).substr(0, 3));
            if (at != std::string_view::npos && at % 3 == 0) month = static_cast<int>(at / 3) + 1;
        }
    }
    if (!day || !month || !year || !time || *year < 1601) return -1;
    const auto [h, m, s] = *time;
    const std::chrono::year_month_day date{std::chrono::year{*year}, std::chrono::month{static_cast<unsigned>(*month)},
                                           std::chrono::day{static_cast<unsigned>(*day)}};
    if (!date.ok() || h < 0 || h > 23 || m < 0 || m > 59 || s < 0 || s > 59) return -1;
    const int64_t days = std::chrono::sys_days{date}.time_since_epoch().count();
    return std::max<int64_t>(days * 86400 + h * 3600 + m * 60 + s, 0);
}

void CookieJar::receive(const Url& from, std::string_view text, int64_t now) {
    if (text.size() > kLongestCookie || text.find_first_of(std::string_view("\r\n\0", 3)) != std::string_view::npos) return;
    std::string_view pair = take_part(text, ';');
    if (pair.find('=') == std::string_view::npos) return;
    Cookie cookie;
    const std::string host = lower(from.host);
    cookie.name = trimmed(take_part(pair, '='));
    cookie.value = trimmed(pair);
    cookie.domain = host;
    cookie.path = default_path(from);
    if (cookie.name.empty()) return;
    bool has_age = false;
    while (!text.empty()) {
        std::string_view value = take_part(text, ';');
        const std::string name = lower(trimmed(take_part(value, '=')));
        value = trimmed(value);
        if (name == "secure") {
            cookie.secure_only = true;
        } else if (name == "path") {
            cookie.path = value.starts_with('/') ? std::string(value) : default_path(from);
        } else if (name == "domain" && !value.empty()) {
            cookie.domain = lower(value.starts_with('.') ? value.substr(1) : value);
            cookie.this_host_only = false;
        } else if (name == "max-age") { // counts more than a date
            const auto seconds = number<int64_t>(value);
            if (!seconds) continue;
            has_age = true;
            cookie.expires = *seconds <= 0 ? 0 : *seconds > INT64_MAX - now ? INT64_MAX : now + *seconds;
        } else if (name == "expires" && !has_age) {
            const int64_t date = parse_cookie_date(value);
            if (date >= 0) cookie.expires = date;
        }
    }
    if (!belongs_to(host, cookie.domain)) return;
    // Nobody may leave cookies for all of "com".
    if (cookie.domain != host && cookie.domain.find('.') == std::string::npos) return;
    if (cookie.domain == host && cookie.domain.find('.') == std::string::npos) cookie.this_host_only = true;

    const auto same = std::find_if(m_cookies.begin(), m_cookies.end(), [&](const Cookie& c) {
        return c.name == cookie.name && c.domain == cookie.domain && c.path == cookie.path;
    });
    if (cookie.expires <= now) { // how a server takes one back
        if (same != m_cookies.end()) m_cookies.erase(same);
        return;
    }
    if (same != m_cookies.end()) {
        *same = std::move(cookie);
        return;
    }
    std::erase_if(m_cookies, [&](const Cookie& c) { return c.expires <= now; });
    if (m_cookies.size() >= kMostCookies) m_cookies.erase(m_cookies.begin());
    m_cookies.push_back(std::move(cookie));
}

std::string CookieJar::for_request(const Url& url, bool secure, int64_t now) const {
    const std::string host = lower(url.host);
    const std::string_view path = path_only(url.path);
    std::vector<const Cookie*> fitting;
    for (const Cookie& cookie : m_cookies) {
        const bool right_host = cookie.this_host_only ? host == cookie.domain : belongs_to(host, cookie.domain);
        if (right_host && lies_in(path, cookie.path) && (secure || !cookie.secure_only) && cookie.expires > now) fitting.push_back(&cookie);
    }
    // The longest path first, then the oldest.
    std::stable_sort(fitting.begin(), fitting.end(), [](const Cookie* a, const Cookie* b) { return a->path.size() > b->path.size(); });
    std::string result;
    for (const Cookie* cookie : fitting) result += (result.empty() ? "" : "; ") + cookie->name + "=" + cookie->value;
    return result;
}

} // namespace anypsp::prx::http
