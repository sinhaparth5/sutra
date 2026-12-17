#include <libpq-fe.h>

#include <cmath>
#include <cstdlib>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

#include "core/nodes.hpp"
#include "runtime/expr.hpp"

namespace sutra {
namespace {

using json = nlohmann::json;
using Conn = std::unique_ptr<PGconn, decltype(&PQfinish)>;
using Result = std::unique_ptr<PGresult, decltype(&PQclear)>;

std::string field(const json& data, const char* k, std::string fallback = "") {
  if (!data.contains(k) || data[k].is_null()) return fallback;
  const auto s = data[k].is_string() ? data[k].get<std::string>() : data[k].dump();
  return s.empty() ? fallback : s;
}

// Keyword arrays rather than a conninfo string, so no field needs quoting. TimeZone UTC and ISO
// dates keep timestamps the same whatever the server is set to.
Conn connect(const json& cred) {
  if (cred.value("type", "") != "postgres")
    throw std::runtime_error("credential must be of type postgres");
  const auto d = cred.value("data", json::object());
  const std::string v[] = {field(d, "host", "localhost"),
                           field(d, "port", "5432"),
                           field(d, "database", "postgres"),
                           field(d, "user"),
                           field(d, "password"),
                           field(d, "sslMode", "prefer"),
                           "10",
                           "-c TimeZone=UTC -c DateStyle=ISO",
                           "sutra"};
  const char* keys[] = {"host",
                        "port",
                        "dbname",
                        "user",
                        "password",
                        "sslmode",
                        "connect_timeout",
                        "options",
                        "application_name",
                        nullptr};
  const char* vals[std::size(v) + 1] = {};
  for (std::size_t i = 0; i < std::size(v); ++i) vals[i] = v[i].c_str();
  Conn c{PQconnectdbParams(keys, vals, 0), &PQfinish};
  if (!c) throw std::runtime_error("postgres: out of memory");
  if (PQstatus(c.get()) != CONNECTION_OK)
    throw std::runtime_error(std::string("postgres: ") + PQerrorMessage(c.get()));
  return c;
}

std::string ident(PGconn* c, const std::string& name) {
  if (name.empty()) throw std::runtime_error("postgres: empty table or column name");
  std::unique_ptr<char, decltype(&PQfreemem)> q{PQescapeIdentifier(c, name.c_str(), name.size()),
                                                &PQfreemem};
  if (!q) throw std::runtime_error(std::string("postgres: ") + PQerrorMessage(c));
  return q.get();
}

// Text-format value as JSON: bool, integers and floats as JSON numbers, json/jsonb parsed, NULL as
// null; numeric stays a string (no precision loss), as does everything else (dates, uuid, arrays).
json value(const PGresult* r, int row, int col) {
  if (PQgetisnull(r, row, col)) return nullptr;
  const char* s = PQgetvalue(r, row, col);
  switch (PQftype(r, col)) {
    case 16:  // bool
      return s[0] == 't';
    case 20:  // int8
    case 21:  // int2
    case 23:  // int4
    case 26:  // oid
      return std::strtoll(s, nullptr, 10);
    case 700:  // float4
    case 701:  // float8
      if (const double d = std::strtod(s, nullptr); std::isfinite(d)) return d;
      return s;  // NaN, Infinity
    case 114:    // json
    case 3802:   // jsonb
      return json::parse(s);
    default:
      return s;
  }
}

class Postgres {
 public:
  Postgres(NodeContext& ctx, std::stop_token stop) : ctx_(ctx), stop_(std::move(stop)) {}

  PGconn* conn(const std::string& credential) {
    if (!c_ || credential != id_) {
      c_ = connect(ctx_.credential(credential, ""));
      id_ = credential;
      // Server NOTICEs go to the node's log, not the process's stderr.
      PQsetNoticeProcessor(
          c_.get(),
          [](void* arg, const char* msg) {
            if (auto& log = static_cast<NodeContext*>(arg)->log) log(msg);
          },
          &ctx_);
    }
    return c_.get();
  }

  // Runs `sql` with `params` bound as $1.. (text format); rows as objects, or {rowCount} for a
  // statement that returns none.
  std::vector<json> run(PGconn* c, const std::string& sql, const json& params) {
    std::vector<std::string> text;
    std::vector<const char*> ptrs;
    text.reserve(params.size());
    for (const auto& p : params) {
      text.push_back(p.is_string() ? p.get<std::string>() : p.dump());
      ptrs.push_back(p.is_null() ? nullptr : text.back().c_str());
    }
    // A stopped execution cancels the running query on the server.
    std::unique_ptr<PGcancelConn, decltype(&PQcancelFinish)> cancel{PQcancelCreate(c),
                                                                    &PQcancelFinish};
    std::stop_callback on_stop(stop_, [&] {
      if (cancel) PQcancelBlocking(cancel.get());
    });
    Result r{PQexecParams(c, sql.c_str(), static_cast<int>(ptrs.size()), nullptr, ptrs.data(),
                          nullptr, nullptr, 0),
             &PQclear};
    const auto st = PQresultStatus(r.get());
    if (st != PGRES_TUPLES_OK && st != PGRES_COMMAND_OK)
      throw std::runtime_error(std::string("postgres: ") + PQerrorMessage(c));
    std::vector<json> rows;
    if (st == PGRES_COMMAND_OK) {
      const std::string n = PQcmdTuples(r.get());
      rows.push_back({{"rowCount", n.empty() ? 0 : std::stoll(n)}});
      return rows;
    }
    for (int i = 0; i < PQntuples(r.get()); ++i) {
      json row = json::object();
      for (int k = 0; k < PQnfields(r.get()); ++k) row[PQfname(r.get(), k)] = value(r.get(), i, k);
      rows.push_back(std::move(row));
    }
    return rows;
  }

 private:
  NodeContext& ctx_;
  std::stop_token stop_;
  Conn c_{nullptr, &PQfinish};
  std::string id_;
};

}  // namespace

Outputs postgres_node(NodeContext& ctx, std::stop_token stop) {
  if (!ctx.credential)
    throw std::runtime_error("credentials need the vault: run under sutra serve");
  static const Items kNone;
  const auto& in = ctx.inputs.empty() ? kNone : ctx.inputs[0];
  expr::Resolver r{ctx, stop};
  Postgres pg{ctx, stop};
  Items out;
  for (std::size_t i = 0; i < in.size(); ++i) {
    const json p = r.resolve(ctx.parameters, in[i], i);
    PGconn* c = pg.conn(p.value("credential", ""));
    const auto op = p.value("operation", "executeQuery");
    std::string sql;
    auto params = json::array();
    if (op == "executeQuery") {
      sql = p.value("query", "");
      params = p.value("queryParams", json::array());
      if (!params.is_array()) throw std::runtime_error("queryParams must be an array");
    } else if (op == "insert" || op == "update") {
      const auto values = p.value("values", json::object());
      if (!values.is_object() || values.empty())
        throw std::runtime_error("values must be an object of column: value");
      const auto table =
          ident(c, p.value("schema", "public")) + "." + ident(c, p.value("table", ""));
      const auto key = p.value("keyColumn", "");
      if (op == "update" && !values.contains(key))
        throw std::runtime_error("values must hold the keyColumn \"" + key + "\"");
      std::string cols, args;
      for (const auto& [k, v] : values.items()) {
        if (op == "update" && k == key) continue;
        params.push_back(v);
        const auto n = "$" + std::to_string(params.size());
        const auto sep = cols.empty() ? "" : ", ";
        cols += sep + ident(c, k) + (op == "update" ? " = " + n : "");
        args += sep + n;
      }
      if (op == "insert") {
        sql = "INSERT INTO " + table + " (" + cols + ") VALUES (" + args + ") RETURNING *";
      } else {
        if (cols.empty()) throw std::runtime_error("values has no column to update");
        params.push_back(values[key]);
        sql = "UPDATE " + table + " SET " + cols + " WHERE " + ident(c, key) + " = $" +
              std::to_string(params.size()) + " RETURNING *";
      }
    } else {
      throw std::runtime_error("operation must be executeQuery, insert or update");
    }
    for (auto& row : pg.run(c, sql, params)) {
      Item o{.json = std::move(row), .binary = {}, .paired = {}};
      o.paired = PairedItem{.item = static_cast<int>(i), .input = 0};
      out.push_back(std::move(o));
    }
  }
  return {{"main", std::move(out)}};
}

}  // namespace sutra
