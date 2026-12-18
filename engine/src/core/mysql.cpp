#include <mysql.h>
#include <openssl/evp.h>

#include <cmath>
#include <cstdlib>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <vector>

#include "core/nodes.hpp"
#include "runtime/expr.hpp"

namespace sutra {
namespace {

using json = nlohmann::json;
using Conn = std::unique_ptr<MYSQL, decltype(&mysql_close)>;
using Stmt = std::unique_ptr<MYSQL_STMT, decltype(&mysql_stmt_close)>;
using Res = std::unique_ptr<MYSQL_RES, decltype(&mysql_free_result)>;

std::string field(const json& data, const char* k, std::string fallback = "") {
  if (!data.contains(k) || data[k].is_null()) return fallback;
  const auto s = data[k].is_string() ? data[k].get<std::string>() : data[k].dump();
  return s.empty() ? fallback : s;
}

// The session runs in UTC with utf8mb4, so TIMESTAMP columns read the same whatever the server's
// zone. sslMode uses the postgres credential's words: disable | prefer (default) | require |
// verify-full.
Conn connect(const json& cred) {
  if (cred.value("type", "") != "mysql")
    throw std::runtime_error("credential must be of type mysql");
  static std::once_flag init;  // mysql_init() would do this too, but not thread-safely
  std::call_once(init, [] { mysql_library_init(0, nullptr, nullptr); });

  const auto d = cred.value("data", json::object());
  Conn c{mysql_init(nullptr), &mysql_close};
  if (!c) throw std::runtime_error("mysql: out of memory");
  const unsigned timeout = 10;
  mysql_options(c.get(), MYSQL_OPT_CONNECT_TIMEOUT, &timeout);
  mysql_options(c.get(), MYSQL_SET_CHARSET_NAME, "utf8mb4");
  mysql_options(c.get(), MYSQL_INIT_COMMAND, "SET time_zone = '+00:00'");
  // Always TCP: the connector would read host "localhost" as the server's Unix socket, which a
  // database in another container or machine doesn't have.
  const unsigned tcp = MYSQL_PROTOCOL_TCP;
  mysql_options(c.get(), MYSQL_OPT_PROTOCOL, &tcp);
  const auto ssl = field(d, "sslMode", "prefer");
  if (ssl != "disable" && ssl != "prefer" && ssl != "require" && ssl != "verify-full")
    throw std::runtime_error("mysql: sslMode must be disable, prefer, require or verify-full");
  // Connector/C 3.4 turns TLS on whenever the certificate is verified (its default), and without
  // verification falls back to plaintext when the server has no TLS: so `require` is checked below.
  // verify-full checks the CA and host name, except for 127.0.0.1 / ::1, which the connector
  // treats as a secure transport.
  const my_bool use_tls = ssl != "disable";
  const my_bool verify = ssl == "verify-full";
  mysql_options(c.get(), MYSQL_OPT_SSL_ENFORCE, &use_tls);
  mysql_options(c.get(), MYSQL_OPT_SSL_VERIFY_SERVER_CERT, &verify);

  const auto host = field(d, "host", "localhost"), user = field(d, "user"),
             pass = field(d, "password"), db = field(d, "database");
  const auto port = static_cast<unsigned>(std::stoul(field(d, "port", "3306")));
  if (!mysql_real_connect(c.get(), host.c_str(), user.c_str(), pass.c_str(),
                          db.empty() ? nullptr : db.c_str(), port, nullptr, 0))
    throw std::runtime_error(std::string("mysql: ") + mysql_error(c.get()));
  if (ssl == "require" && !mysql_get_ssl_cipher(c.get()))
    throw std::runtime_error("mysql: sslMode is require but the server does not offer TLS");
  return c;
}

std::string ident(const std::string& name) {
  if (name.empty() || name.find('\0') != std::string::npos)
    throw std::runtime_error("mysql: empty or invalid table or column name");
  std::string q = "`";
  for (const char ch : name) q += ch == '`' ? "``" : std::string(1, ch);
  return q + "`";
}

std::string base64(const std::string& s) {
  std::string out(4 * ((s.size() + 2) / 3), '\0');
  EVP_EncodeBlock(reinterpret_cast<unsigned char*>(out.data()),
                  reinterpret_cast<const unsigned char*>(s.data()), static_cast<int>(s.size()));
  return out;
}

// A column value, fetched as text, as JSON: integers and floats as numbers, JSON parsed, binary
// (BLOB, BINARY, BIT) as base64, DECIMAL and dates as MySQL prints them (no precision loss).
json value(const MYSQL_FIELD& f, std::string s) {
  switch (f.type) {
    case MYSQL_TYPE_TINY:
    case MYSQL_TYPE_SHORT:
    case MYSQL_TYPE_INT24:
    case MYSQL_TYPE_LONG:
    case MYSQL_TYPE_LONGLONG:
    case MYSQL_TYPE_YEAR:
      if (f.flags & UNSIGNED_FLAG) return std::strtoull(s.c_str(), nullptr, 10);
      return std::strtoll(s.c_str(), nullptr, 10);
    case MYSQL_TYPE_FLOAT:
    case MYSQL_TYPE_DOUBLE:
      if (const double d = std::strtod(s.c_str(), nullptr); std::isfinite(d)) return d;
      return s;
    case MYSQL_TYPE_DECIMAL:
    case MYSQL_TYPE_NEWDECIMAL:
    case MYSQL_TYPE_DATE:
    case MYSQL_TYPE_NEWDATE:
    case MYSQL_TYPE_TIME:
    case MYSQL_TYPE_DATETIME:
    case MYSQL_TYPE_TIMESTAMP:
      return s;
    case MYSQL_TYPE_JSON:
      return json::parse(s);
    default:
      if (f.charsetnr == 63) return base64(s);  // 63 = binary
      // MariaDB's JSON is LONGTEXT; its extended metadata names the format.
      if (MARIADB_CONST_STRING fmt{};
          !mariadb_field_attr(&fmt, &f, MARIADB_FIELD_ATTR_FORMAT_NAME) &&
          std::string_view{fmt.str, fmt.length} == "json")
        return json::parse(s);
      return s;
  }
}

// One bound parameter; MYSQL_BIND points into it, so the vector holding these must not grow.
struct Param {
  long long i = 0;
  double d = 0;
  std::string s;
  unsigned long len = 0;
};

std::string stmt_error(MYSQL_STMT* st) { return std::string("mysql: ") + mysql_stmt_error(st); }

// Runs `sql` with `params` bound as ? in order; rows as objects, or {rowCount, insertId} for a
// statement that returns none.
std::vector<json> run(MYSQL* c, const std::string& sql, const json& params) {
  Stmt st{mysql_stmt_init(c), &mysql_stmt_close};
  if (!st) throw std::runtime_error(std::string("mysql: ") + mysql_error(c));
  if (mysql_stmt_prepare(st.get(), sql.c_str(), sql.size()))
    throw std::runtime_error(stmt_error(st.get()));
  if (mysql_stmt_param_count(st.get()) != params.size())
    throw std::runtime_error(
        "mysql: the query has " + std::to_string(mysql_stmt_param_count(st.get())) +
        " ? placeholders but " + std::to_string(params.size()) + " queryParams");

  std::vector<Param> vals(params.size());
  std::vector<MYSQL_BIND> in(params.size());
  for (std::size_t k = 0; k < params.size(); ++k) {
    const auto& p = params[k];
    auto& v = vals[k];
    auto& b = in[k];
    b = {};
    if (p.is_null()) {
      b.buffer_type = MYSQL_TYPE_NULL;
    } else if (p.is_boolean() || p.is_number_integer()) {
      v.i = p.is_boolean()           ? p.get<bool>()
            : p.is_number_unsigned() ? static_cast<long long>(p.get<unsigned long long>())
                                     : p.get<long long>();
      b.buffer_type = MYSQL_TYPE_LONGLONG;
      b.buffer = &v.i;
      b.is_unsigned = p.is_number_unsigned();
    } else if (p.is_number_float()) {
      v.d = p.get<double>();
      b.buffer_type = MYSQL_TYPE_DOUBLE;
      b.buffer = &v.d;
    } else {
      v.s = p.is_string() ? p.get<std::string>() : p.dump();
      v.len = v.s.size();
      b.buffer_type = MYSQL_TYPE_STRING;
      b.buffer = v.s.data();
      b.buffer_length = v.len;
      b.length = &v.len;
    }
  }
  if (!in.empty() && mysql_stmt_bind_param(st.get(), in.data()))
    throw std::runtime_error(stmt_error(st.get()));
  if (mysql_stmt_execute(st.get())) throw std::runtime_error(stmt_error(st.get()));

  std::vector<json> rows;
  const Res meta{mysql_stmt_result_metadata(st.get()), &mysql_free_result};
  if (!meta) {
    json r = {{"rowCount", mysql_stmt_affected_rows(st.get())}};
    if (const auto id = mysql_stmt_insert_id(st.get())) r["insertId"] = id;
    rows.push_back(std::move(r));
    return rows;
  }

  // Every column is fetched as text; a value longer than its buffer is fetched again in full.
  const auto n = mysql_num_fields(meta.get());
  const MYSQL_FIELD* fields = mysql_fetch_fields(meta.get());
  std::vector<std::string> buf(n, std::string(256, '\0'));
  std::vector<unsigned long> len(n);
  std::vector<my_bool> null(n);
  std::vector<MYSQL_BIND> out(n);
  for (unsigned k = 0; k < n; ++k) {
    out[k] = {};
    out[k].buffer_type = MYSQL_TYPE_STRING;
    out[k].buffer = buf[k].data();
    out[k].buffer_length = buf[k].size();
    out[k].length = &len[k];
    out[k].is_null = &null[k];
  }
  if (mysql_stmt_bind_result(st.get(), out.data()) || mysql_stmt_store_result(st.get()))
    throw std::runtime_error(stmt_error(st.get()));
  for (;;) {
    const int rc = mysql_stmt_fetch(st.get());
    if (rc == MYSQL_NO_DATA) break;
    if (rc == 1) throw std::runtime_error(stmt_error(st.get()));
    json row = json::object();
    for (unsigned k = 0; k < n; ++k) {
      if (null[k]) {
        row[fields[k].name] = nullptr;
        continue;
      }
      std::string s;
      if (len[k] <= buf[k].size()) {
        s.assign(buf[k].data(), len[k]);
      } else {  // truncated (rc == MYSQL_DATA_TRUNCATED)
        s.resize(len[k]);
        MYSQL_BIND full{};
        full.buffer_type = MYSQL_TYPE_STRING;
        full.buffer = s.data();
        full.buffer_length = s.size();
        if (mysql_stmt_fetch_column(st.get(), &full, k, 0))
          throw std::runtime_error(stmt_error(st.get()));
      }
      row[fields[k].name] = value(fields[k], std::move(s));
    }
    rows.push_back(std::move(row));
  }
  return rows;
}

}  // namespace

Outputs mysql_node(NodeContext& ctx, std::stop_token stop) {
  if (!ctx.credential)
    throw std::runtime_error("credentials need the vault: run under sutra serve");
  static const Items kNone;
  const auto& in = ctx.inputs.empty() ? kNone : ctx.inputs[0];
  expr::Resolver r{ctx, stop};
  Conn c{nullptr, &mysql_close};
  std::string id;
  json cred;
  Items out;
  for (std::size_t i = 0; i < in.size(); ++i) {
    const json p = r.resolve(ctx.parameters, in[i], i);
    if (!c || p.value("credential", "") != id) {
      id = p.value("credential", "");
      cred = ctx.credential(id, "");
      c = connect(cred);
    }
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
      const auto table = ident(p.value("table", ""));
      const auto key = p.value("keyColumn", "");
      if (op == "update" && !values.contains(key))
        throw std::runtime_error("values must hold the keyColumn \"" + key + "\"");
      std::string cols, args;
      for (const auto& [k, v] : values.items()) {
        if (op == "update" && k == key) continue;
        params.push_back(v);
        const auto sep = cols.empty() ? "" : ", ";
        cols += sep + ident(k) + (op == "update" ? " = ?" : "");
        args += sep + std::string("?");
      }
      if (op == "insert") {
        sql = "INSERT INTO " + table + " (" + cols + ") VALUES (" + args + ")";
      } else {
        if (cols.empty()) throw std::runtime_error("values has no column to update");
        params.push_back(values[key]);
        sql = "UPDATE " + table + " SET " + cols + " WHERE " + ident(key) + " = ?";
      }
    } else {
      throw std::runtime_error("operation must be executeQuery, insert or update");
    }

    // A stopped execution kills the running query from a second connection.
    const auto thread = mysql_thread_id(c.get());
    std::stop_callback on_stop(stop, [&] {
      try {
        const auto k = connect(cred);
        mysql_query(k.get(), ("KILL QUERY " + std::to_string(thread)).c_str());
      } catch (const std::exception&) {  // the query then runs to completion
      }
    });
    for (auto& row : run(c.get(), sql, params)) {
      Item o{.json = std::move(row), .binary = {}, .paired = {}};
      o.paired = PairedItem{.item = static_cast<int>(i), .input = 0};
      out.push_back(std::move(o));
    }
  }
  return {{"main", std::move(out)}};
}

}  // namespace sutra
