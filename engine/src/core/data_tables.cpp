#include "core/data_tables.hpp"

#include <algorithm>
#include <charconv>
#include <cmath>
// GCC 14/15 at -O2 report a false -Wmaybe-uninitialized inside libstdc++'s regex compiler.
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wmaybe-uninitialized"
#endif
#include <regex>
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic pop
#endif
#include <set>

#include "core/nodes.hpp"
#include "core/uuid.hpp"
#include "runtime/expr.hpp"
#include "storage/db.hpp"
#include "storage/writer.hpp"

namespace sutra {

namespace {

using json = nlohmann::json;
using storage::Connection;

constexpr std::string_view kNow = "strftime('%Y-%m-%dT%H:%M:%fZ', 'now')";
constexpr std::string_view kTableSelect =
    "SELECT id, name, columns_json, row_count, bytes, created_at, updated_at FROM data_tables ";

struct Table {
  std::string id;
  json columns;
  const json* unique = nullptr;  // into columns

  const json* column(const std::string& name) const {
    for (const auto& c : columns)
      if (c["name"] == name) return &c;
    return nullptr;
  }
};

json table_json(const storage::Stmt& s) {
  return {{"id", s.text(0)},        {"name", s.text(1)},   {"columns", json::parse(s.text(2))},
          {"rowCount", s.int64(3)}, {"bytes", s.int64(4)}, {"createdAt", s.text(5)},
          {"updatedAt", s.text(6)}};
}

// By id or name; 404 if neither.
Table load(Connection& c, const std::string& ref) {
  auto s = c.query(std::string{kTableSelect} + "WHERE id = ?1 OR name = ?1");
  s.bind(ref);
  if (!s.step()) throw DataTableError{404, "data table \"" + ref + "\" not found"};
  Table t{.id = std::string{s.text(0)}, .columns = json::parse(s.text(2))};
  for (const auto& col : t.columns)
    if (col.value("unique", false)) t.unique = &col;
  return t;
}

void check_name(const json& v, std::string_view what) {
  static const std::regex ok{R"([A-Za-z0-9_-][A-Za-z0-9_ -]{0,63})"};
  if (!v.is_string() || !std::regex_match(v.get_ref<const std::string&>(), ok))
    throw DataTableError{
        400, std::string{what} + " must be 1-64 letters, digits, _, - or spaces (not first)"};
}

// Checked and normalized to [{name, type, unique?}].
json check_columns(const json& cols) {
  if (!cols.is_array()) throw DataTableError{400, "\"columns\" must be an array"};
  json out = json::array();
  std::set<std::string> names;
  int uniques = 0;
  for (const auto& c : cols) {
    if (!c.is_object()) throw DataTableError{400, "each column must be an object"};
    check_name(c.value("name", json{}), "a column name");
    const auto name = c["name"].get<std::string>();
    if (name == "id" || name == "createdAt" || name == "updatedAt")
      throw DataTableError{400, "column name \"" + name + "\" is reserved"};
    if (!names.insert(name).second)
      throw DataTableError{400, "column \"" + name + "\" appears twice"};
    const auto type = c.value("type", "");
    if (type != "string" && type != "number" && type != "boolean" && type != "date" &&
        type != "json")
      throw DataTableError{
          400, "column \"" + name + "\": type must be string, number, boolean, date or json"};
    json col = {{"name", name}, {"type", type}};
    if (c.value("unique", false)) {
      if (++uniques > 1) throw DataTableError{400, "only one column can be unique"};
      col["unique"] = true;
    }
    out.push_back(std::move(col));
  }
  return out;
}

// `v` as a value of column `col`, or a 400.
json coerce(const json& col, const json& v) {
  if (v.is_null()) return v;
  const auto& type = col["type"].get_ref<const std::string&>();
  const auto bad = [&] {
    auto shown = v.dump();
    if (shown.size() > 60) shown = shown.substr(0, 57) + "...";
    return DataTableError{
        400, "column \"" + col["name"].get<std::string>() + "\" is " + type + ", not " + shown};
  };
  const auto* s = v.is_string() ? &v.get_ref<const std::string&>() : nullptr;
  if (type == "string") {
    if (s) return v;
    if (v.is_number() || v.is_boolean()) return v.dump();
    throw bad();
  }
  if (type == "number") {
    if (v.is_number()) return v;
    if (!s || s->empty()) throw bad();
    const auto* end = s->data() + s->size();
    std::int64_t i = 0;
    if (auto [p, ec] = std::from_chars(s->data(), end, i); ec == std::errc{} && p == end) return i;
    double d = 0;
    if (auto [p, ec] = std::from_chars(s->data(), end, d);
        ec == std::errc{} && p == end && std::isfinite(d))
      return d;
    throw bad();
  }
  if (type == "boolean") {
    if (v.is_boolean()) return v;
    if (s && (*s == "true" || *s == "false")) return *s == "true";
    throw bad();
  }
  if (type == "date") {
    static const std::regex iso{R"(\d{4}-\d{2}-\d{2}([T ].*)?)"};
    if (s && std::regex_match(*s, iso)) return v;
    throw bad();
  }
  return v;  // json
}

// `values` checked against the table: only its columns, each value converted.
json clean(const Table& t, const json& values) {
  if (!values.is_object()) throw DataTableError{400, "values must be an object of column: value"};
  json out = json::object();
  for (const auto& [k, v] : values.items()) {
    const auto* col = t.column(k);
    if (!col) throw DataTableError{400, "\"" + k + "\" is not a column of this table"};
    out[k] = coerce(*col, v);
  }
  return out;
}

// The unique column's value as stored in `key`; null when there is none.
json key_of(const Table& t, const json& stored) {
  if (!t.unique) return nullptr;
  const auto it = stored.find((*t.unique)["name"].get<std::string>());
  return it == stored.end() || it->is_null() ? json{} : json(it->dump());
}

void bind_key(storage::Stmt& s, int i, const json& key) {
  if (key.is_null())
    s.bind_at(i, nullptr);
  else
    s.bind_at(i, key.get_ref<const std::string&>());
}

constexpr std::string_view kRowSelect =
    "SELECT id, values_json, created_at, updated_at FROM data_table_rows ";

json row_json(const Table& t, const storage::Stmt& s) {
  const auto stored = json::parse(s.text(1));
  json r = {{"id", s.int64(0)}, {"createdAt", s.text(2)}, {"updatedAt", s.text(3)}};
  for (const auto& c : t.columns) {
    const auto& name = c["name"].get_ref<const std::string&>();
    r[name] = stored.value(name, json{});
  }
  return r;
}

std::int64_t setting(Connection& c, std::string_view key, std::int64_t fallback) {
  auto s = c.query("SELECT value FROM settings WHERE key = ?");
  s.bind(key);
  if (!s.step()) return fallback;
  std::int64_t n = 0;
  const auto v = s.text(0);
  return std::from_chars(v.data(), v.data() + v.size(), n).ec == std::errc{} && n > 0 ? n
                                                                                      : fallback;
}

// 409 if another row of the table already holds `key`.
void check_free(Connection& c, const Table& t, const json& key, std::int64_t except = 0) {
  if (key.is_null()) return;
  auto s = c.query("SELECT 1 FROM data_table_rows WHERE table_id = ? AND key = ? AND id != ?");
  s.bind(t.id, key.get_ref<const std::string&>(), except);
  if (s.step())
    throw DataTableError{409, "a row with " + (*t.unique)["name"].get<std::string>() + " = " +
                                  key.get<std::string>() + " already exists"};
}

json insert_row(Connection& c, const Table& t, const json& values) {
  auto limit = c.query("SELECT row_count FROM data_tables WHERE id = ?");
  limit.bind(t.id);
  limit.step();
  const auto max_rows = setting(c, "dataTables.maxRows", DataTables::kMaxRows);
  if (limit.int64(0) >= max_rows)
    throw DataTableError{409, "the table is full (" + std::to_string(max_rows) +
                                  " rows, settings dataTables.maxRows)"};
  const auto text = values.dump();
  auto total = c.query("SELECT coalesce(sum(bytes), 0) FROM data_tables");
  total.step();
  const auto max_bytes = setting(c, "dataTables.maxBytes", DataTables::kMaxBytes);
  if (total.int64(0) + std::ssize(text) > max_bytes)
    throw DataTableError{409, "data tables are full (" + std::to_string(max_bytes) +
                                  " bytes, settings dataTables.maxBytes)"};
  const auto key = key_of(t, values);
  check_free(c, t, key);
  auto s = c.query(
      "INSERT INTO data_table_rows(table_id, key, values_json, created_at, "
      "updated_at) VALUES (?1, ?2, ?3, " +
      std::string{kNow} + ", " + std::string{kNow} +
      ") RETURNING id, values_json, created_at, updated_at");
  s.bind_at(1, t.id);
  bind_key(s, 2, key);
  s.bind_at(3, text);
  s.step();
  return row_json(t, s);
}

// Merges `values` (already clean) into row `id`; 404 if it is gone.
json merge_row(Connection& c, const Table& t, std::int64_t id, const json& values) {
  auto cur = c.query(std::string{kRowSelect} + "WHERE table_id = ? AND id = ?");
  cur.bind(t.id, id);
  if (!cur.step()) throw DataTableError{404, "row " + std::to_string(id) + " not found"};
  auto stored = json::parse(cur.text(1));
  stored.update(values);
  const auto key = key_of(t, stored);
  check_free(c, t, key, id);
  auto s = c.query(
      "UPDATE data_table_rows SET key = ?1, values_json = ?2, updated_at = " + std::string{kNow} +
      " WHERE id = ?3 RETURNING id, values_json, created_at, updated_at");
  bind_key(s, 1, key);
  s.bind_at(2, stored.dump());
  s.bind_at(3, id);
  s.step();
  return row_json(t, s);
}

// Ids of the rows whose `column` equals `value`, by id, at most `limit` (0 = all).
std::vector<std::int64_t> matching(Connection& c, const Table& t, const std::string& column,
                                   const json& value, std::int64_t limit) {
  const auto* col = t.column(column);
  if (!col) throw DataTableError{400, "\"" + column + "\" is not a column of this table"};
  const auto v = coerce(*col, value);
  // The unique column is indexed (key = its JSON text); others are scanned.
  // ponytail: no index on other columns; add expression indexes per column if tables get big.
  const bool by_key = col == t.unique && !v.is_null();
  auto s = c.query(by_key ? "SELECT id FROM data_table_rows WHERE table_id = ?1 AND key = ?3 "
                            "ORDER BY id LIMIT ?4"
                          : "SELECT id FROM data_table_rows WHERE table_id = ?1 AND "
                            "coalesce(values_json -> ?2, 'null') = ?3 ORDER BY id LIMIT ?4");
  s.bind(t.id, "$.\"" + column + "\"", v.dump(), limit > 0 ? limit : -1);
  std::vector<std::int64_t> ids;
  while (s.step()) ids.push_back(s.int64(0));
  return ids;
}

}  // namespace

json DataTables::list() {
  auto r = db_.read();
  auto s = r->query(std::string{kTableSelect} + "ORDER BY name");
  json out = json::array();
  while (s.step()) out.push_back(table_json(s));
  return out;
}

json DataTables::get(const std::string& table) {
  auto r = db_.read();
  const auto id = load(*r, table).id;
  auto s = r->query(std::string{kTableSelect} + "WHERE id = ?");
  s.bind(id);
  s.step();
  return table_json(s);
}

json DataTables::create(const json& body) {
  if (!body.is_object()) throw DataTableError{400, "body must be an object"};
  check_name(body.value("name", json{}), "\"name\"");
  const auto name = body["name"].get<std::string>();
  const auto columns = check_columns(body.value("columns", json::array()));
  const auto id = uuid_v7();
  writer_
      .submit([&](Connection& c) {
        auto taken = c.query("SELECT 1 FROM data_tables WHERE name = ?");
        taken.bind(name);
        if (taken.step()) throw DataTableError{409, "a table named \"" + name + "\" exists"};
        c.query(
             "INSERT INTO data_tables(id, name, columns_json, created_at, updated_at) VALUES "
             "(?, ?, ?, " +
             std::string{kNow} + ", " + std::string{kNow} + ")")
            .bind(id, name, columns.dump())
            .run();
      })
      .get();
  return get(id);
}

json DataTables::update(const std::string& table, const json& body) {
  if (!body.is_object()) throw DataTableError{400, "body must be an object"};
  if (body.contains("name")) check_name(body["name"], "\"name\"");
  const auto columns = body.contains("columns") ? check_columns(body["columns"]) : json{};
  const auto id =
      writer_
          .submit([&](Connection& c) {
            auto t = load(c, table);
            if (body.contains("name")) {
              const auto name = body["name"].get<std::string>();
              auto taken = c.query("SELECT 1 FROM data_tables WHERE name = ? AND id != ?");
              taken.bind(name, t.id);
              if (taken.step()) throw DataTableError{409, "a table named \"" + name + "\" exists"};
              c.query("UPDATE data_tables SET name = ? WHERE id = ?").bind(name, t.id).run();
            }
            if (!columns.is_null()) {
              const auto before = t.unique ? (*t.unique)["name"] : json{};
              Table next{.id = t.id, .columns = columns};
              for (const auto& col : next.columns)
                if (col.value("unique", false)) next.unique = &col;
              // A new unique column: every row's key is recomputed, and must differ.
              if (next.unique && (*next.unique)["name"] != before) {
                std::vector<std::pair<std::int64_t, json>> keys;
                std::set<std::string> seen;
                auto rows =
                    c.query("SELECT id, values_json FROM data_table_rows WHERE table_id = ?");
                rows.bind(t.id);
                while (rows.step()) {
                  auto stored = json::parse(rows.text(1));
                  const auto& name = (*next.unique)["name"];
                  if (stored.contains(name)) stored[name] = coerce(*next.unique, stored[name]);
                  auto key = key_of(next, stored);
                  if (!key.is_null() && !seen.insert(key.get<std::string>()).second)
                    throw DataTableError{
                        409, "column \"" + name.get<std::string>() + "\" has duplicate values"};
                  keys.emplace_back(rows.int64(0), std::move(key));
                }
                for (const auto& [row, key] : keys) {
                  auto s = c.query("UPDATE data_table_rows SET key = ? WHERE id = ?");
                  bind_key(s, 1, key);
                  s.bind_at(2, row);
                  s.run();
                }
              } else if (!next.unique && t.unique) {
                c.query("UPDATE data_table_rows SET key = NULL WHERE table_id = ?")
                    .bind(t.id)
                    .run();
              }
              c.query("UPDATE data_tables SET columns_json = ? WHERE id = ?")
                  .bind(columns.dump(), t.id)
                  .run();
            }
            c.query("UPDATE data_tables SET updated_at = " + std::string{kNow} + " WHERE id = ?")
                .bind(t.id)
                .run();
            return t.id;
          })
          .get();
  return get(id);
}

void DataTables::remove(const std::string& table) {
  writer_
      .submit([&](Connection& c) {
        const auto t = load(c, table);
        c.query("DELETE FROM data_tables WHERE id = ?").bind(t.id).run();
      })
      .get();
}

json DataTables::rows(const std::string& table, std::int64_t after, std::int64_t limit) {
  auto r = db_.read();
  const auto t = load(*r, table);
  auto s = r->query(std::string{kRowSelect} + "WHERE table_id = ? AND id > ? ORDER BY id LIMIT ?");
  s.bind(t.id, after, limit + 1);
  json items = json::array(), next = nullptr;
  while (s.step()) {
    if (std::ssize(items) == limit) {
      next = std::to_string(items.back()["id"].get<std::int64_t>());
      break;
    }
    items.push_back(row_json(t, s));
  }
  return {{"items", std::move(items)}, {"nextCursor", std::move(next)}};
}

json DataTables::find(const std::string& table, const std::string& column, const json& value,
                      std::int64_t limit) {
  auto r = db_.read();
  const auto t = load(*r, table);
  json out = json::array();
  for (const auto id : matching(*r, t, column, value, limit)) {
    auto s = r->query(std::string{kRowSelect} + "WHERE id = ?");
    s.bind(id);
    if (s.step()) out.push_back(row_json(t, s));
  }
  return out;
}

json DataTables::insert(const std::string& table, const json& values) {
  return writer_
      .submit([&](Connection& c) {
        const auto t = load(c, table);
        return insert_row(c, t, clean(t, values));
      })
      .get();
}

json DataTables::insert_many(const std::string& table, const json& rows) {
  if (!rows.is_array()) throw DataTableError{400, "\"rows\" must be an array"};
  return writer_
      .submit([&](Connection& c) {
        const auto t = load(c, table);
        json out = json::array();
        for (const auto& v : rows) out.push_back(insert_row(c, t, clean(t, v)));
        return out;
      })
      .get();
}

json DataTables::upsert(const std::string& table, const json& values) {
  return writer_
      .submit([&](Connection& c) {
        const auto t = load(c, table);
        if (!t.unique) throw DataTableError{400, "upsert needs a unique column"};
        const auto v = clean(t, values);
        const auto key = key_of(t, v);
        if (key.is_null())
          throw DataTableError{400, "upsert needs a value for the unique column \"" +
                                        (*t.unique)["name"].get<std::string>() + "\""};
        auto s = c.query("SELECT id FROM data_table_rows WHERE table_id = ? AND key = ?");
        s.bind(t.id, key.get_ref<const std::string&>());
        if (s.step()) {
          const auto id = s.int64(0);
          return merge_row(c, t, id, v);
        }
        return insert_row(c, t, v);
      })
      .get();
}

json DataTables::update_row(const std::string& table, std::int64_t row, const json& values) {
  return writer_
      .submit([&](Connection& c) {
        const auto t = load(c, table);
        return merge_row(c, t, row, clean(t, values));
      })
      .get();
}

json DataTables::update_where(const std::string& table, const std::string& column,
                              const json& value, const json& values) {
  return writer_
      .submit([&](Connection& c) {
        const auto t = load(c, table);
        const auto v = clean(t, values);
        json out = json::array();
        for (const auto id : matching(c, t, column, value, 0))
          out.push_back(merge_row(c, t, id, v));
        return out;
      })
      .get();
}

void DataTables::delete_row(const std::string& table, std::int64_t row) {
  writer_
      .submit([&](Connection& c) {
        const auto t = load(c, table);
        auto s = c.query("DELETE FROM data_table_rows WHERE table_id = ? AND id = ? RETURNING id");
        s.bind(t.id, row);
        if (!s.step()) throw DataTableError{404, "row " + std::to_string(row) + " not found"};
      })
      .get();
}

json DataTables::delete_where(const std::string& table, const std::string& column,
                              const json& value) {
  return writer_
      .submit([&](Connection& c) {
        const auto t = load(c, table);
        json out = json::array();
        for (const auto id : matching(c, t, column, value, 0)) {
          auto s = c.query(std::string{kRowSelect} + "WHERE id = ?");
          s.bind(id);
          s.step();
          out.push_back(row_json(t, s));
          c.query("DELETE FROM data_table_rows WHERE id = ?").bind(id).run();
        }
        return out;
      })
      .get();
}

// --- dataTable node -------------------------------------------------------------------------

Outputs data_table_node(NodeContext& ctx, std::stop_token stop) {
  if (!ctx.tables) throw std::runtime_error("dataTable needs sutra's database (not --no-persist)");
  static const Items kNone;
  const auto& in = ctx.inputs.empty() ? kNone : ctx.inputs[0];
  expr::Resolver r{ctx, stop};
  Outputs out;
  for (std::size_t i = 0; i < in.size(); ++i) {
    const json p = r.resolve(ctx.parameters, in[i], i);
    const auto table = p.value("table", "");
    if (table.empty()) throw std::runtime_error("table is required");
    const auto op = p.value("operation", "insert");
    const auto column = p.value("filterColumn", "");
    const auto value = p.value("filterValue", json{});
    const auto values = p.value("values", json::object());
    const auto need_filter = [&] {
      if (column.empty()) throw std::runtime_error(op + " needs filterColumn");
    };
    json rows = json::array();
    if (op == "insert") {
      rows.push_back(ctx.tables->insert(table, values));
    } else if (op == "upsert") {
      rows.push_back(ctx.tables->upsert(table, values));
    } else if (op == "get") {
      const auto limit = p.value("limit", json(100));
      if (!limit.is_number_integer() || limit.get<std::int64_t>() < 1)
        throw std::runtime_error("limit must be an integer >= 1");
      rows = column.empty() ? ctx.tables->rows(table, 0, limit.get<std::int64_t>())["items"]
                            : ctx.tables->find(table, column, value, limit.get<std::int64_t>());
    } else if (op == "update") {
      need_filter();
      rows = ctx.tables->update_where(table, column, value, values);
    } else if (op == "delete") {
      need_filter();
      rows = ctx.tables->delete_where(table, column, value);
    } else if (op == "exists") {
      need_filter();
      const bool hit = !ctx.tables->find(table, column, value, 1).empty();
      auto o = in[i];
      o.paired = PairedItem{.item = static_cast<int>(i), .input = 0};
      out[hit ? "true" : "false"].push_back(std::move(o));
      continue;
    } else {
      throw std::runtime_error("operation must be insert, upsert, get, update, delete or exists");
    }
    for (auto& row : rows) {
      Item o{.json = std::move(row), .binary = {}, .paired = {}};
      o.paired = PairedItem{.item = static_cast<int>(i), .input = 0};
      out["main"].push_back(std::move(o));
    }
  }
  return out;
}

}  // namespace sutra
