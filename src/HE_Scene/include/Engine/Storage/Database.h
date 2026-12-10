#pragma once
// Engine::Storage::Database (docs/engine-api-inventory/Storage.md "Database"):
// SQLite, behind the project's Files permission. One statement per call; values
// are bound to the `?` placeholders from a JSON array (`params`), never pasted
// into the SQL. At most 16 connections and 10000 rows per query. C++ passes and
// gets JSON text; Lua and Python pass and get tables / lists.
#include <cstdint>
#include <string>

namespace Engine {

// An open database. 0 = it did not open (no permission, bad path): isValid() false.
class Connection
{
public:
    constexpr Connection() = default;
    constexpr Connection(uint32_t id) : m_id(id) {}
    constexpr uint32_t id() const { return m_id; }
    constexpr operator uint32_t() const { return m_id; }
    constexpr bool isValid() const { return m_id != 0; }

    void        close() const;
    bool        execute(const std::string& sql, const std::string& params = "[]") const;
    std::string query(const std::string& sql, const std::string& params = "[]") const;
    int         changes() const;
    double      lastInsertId() const;
    std::string lastError() const;

private:
    uint32_t m_id = 0;
};

namespace Storage::Database {

// Creates the file when it is missing.
::Engine::Connection open(const std::string& path);

namespace Connection {
bool        isValid(::Engine::Connection db);
void        close(::Engine::Connection db);
// A statement without rows (CREATE, INSERT …). False on failure: lastError() says why.
bool        execute(::Engine::Connection db, const std::string& sql, const std::string& params = "[]");
// The rows as a JSON array of objects (column → value; a BLOB reads null). Cut at
// 10000 rows, with lastError() set.
std::string query(::Engine::Connection db, const std::string& sql, const std::string& params = "[]");
// Rows the last execute changed.
int         changes(::Engine::Connection db);
// A double, exact to 2^53: row ids past 2^31 do not wrap.
double      lastInsertId(::Engine::Connection db);
// Empty when the last execute/query worked.
std::string lastError(::Engine::Connection db);
} // namespace Connection

} // namespace Storage::Database

} // namespace Engine
