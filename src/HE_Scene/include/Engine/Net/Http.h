#pragma once
// Engine::Net::Http (docs/engine-api-inventory/Net.md "Http"): one HTTP request
// at a time from game code. A request answers later: onHttpResponse fires when it
// is done (Object::onHttpResponse, the On Http Response node, onHttpResponse in
// Lua/Python), and the HttpRequest says what came back. Needs the project's
// Network permission.
#include <Engine/EngineTypes.h>
#include <cstdint>
#include <string>

namespace Engine {

// A started request. 0 = it never started (empty URL, no permission, no backend):
// isValid() false. The engine keeps the last 32 answers; an older or forgotten
// one reads like an unknown one (not done, status 0).
class HttpRequest
{
public:
    constexpr HttpRequest() = default;
    constexpr HttpRequest(uint32_t id) : m_id(id) {}
    constexpr uint32_t id() const { return m_id; }
    constexpr operator uint32_t() const { return m_id; }
    constexpr bool isValid() const { return m_id != 0; }

    bool        isDone() const;
    bool        isOk() const;
    int         status() const;
    std::string body() const;
    std::string error() const;
    void        forget() const;

private:
    uint32_t m_id = 0;
};

namespace Net::Http {

::Engine::HttpRequest get(const std::string& url);
// `contentType` is a MIME type; empty = application/json.
::Engine::HttpRequest post(const std::string& url, const std::string& contentType, const std::string& body);
// False only on a Linux build without libcurl, where every request fails.
bool isAvailable();

namespace HttpRequest {
// Valid = it started; the answer may still be on its way.
bool        isValid(::Engine::HttpRequest request);
// The answer arrived (what onHttpResponse announces).
bool        isDone(::Engine::HttpRequest request);
// The server answered at all: a 404 is ok, with status 404.
bool        isOk(::Engine::HttpRequest request);
// The HTTP status, 0 without an answer.
int         status(::Engine::HttpRequest request);
std::string body(::Engine::HttpRequest request);
// Empty when ok.
std::string error(::Engine::HttpRequest request);
// Drop the answer early (optional; the engine keeps only the last 32 anyway).
void        forget(::Engine::HttpRequest request);
} // namespace HttpRequest

} // namespace Net::Http

} // namespace Engine
