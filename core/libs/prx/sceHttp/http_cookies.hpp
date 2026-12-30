#pragma once

#include "libs/prx/sceHttp/http_text.hpp"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

// Cookies (RFC 6265): small texts that a server leaves with the program and gets back with later requests. Nothing here
// knows about the PSP. Times are seconds since 1970.

namespace anypsp::prx::http {

class CookieJar {
public:
    /// The value of a `Set-Cookie` header that came from `from`. Cookies for other servers are not taken.
    void receive(const Url& from, std::string_view text, int64_t now);
    /// The value of the `Cookie` header for a request, or nothing. `secure` includes those that are only for https.
    std::string for_request(const Url& url, bool secure, int64_t now) const;
    void clear() { m_cookies.clear(); }

private:
    struct Cookie {
        std::string name, value, domain, path;
        bool this_host_only = true, secure_only = false;
        int64_t expires = INT64_MAX; // those without a time stay until the program ends
        bool operator==(const Cookie&) const = default;
    };
    std::vector<Cookie> m_cookies; // the oldest first
};

/// A date as servers write it, such as "Wed, 21 Oct 2015 07:28:00 GMT". -1 when it is not one.
int64_t parse_cookie_date(std::string_view text);

} // namespace anypsp::prx::http
