#pragma once

#include <cstdint>
#include <stdexcept>
#include <string>
#include <string_view>

#include <nlohmann/json.hpp>

namespace sutra {

namespace storage {
class Database;
class Writer;
}  // namespace storage

// 400 bad input, 404 no such table or row, 409 a unique clash, a taken name or a size limit.
struct DataTableError : std::runtime_error {
  DataTableError(unsigned status, const std::string& what)
      : std::runtime_error(what), status(status) {}
  unsigned status;
};

// Data Tables (#86): user tables in sutra's own SQLite, for state that outlives a run. Shared by
// the REST API and the dataTable node.
//
// A table: {id, name, columns: [{name, type, unique?}], rowCount, bytes, createdAt, updatedAt}.
// Column types string | number | boolean | date (ISO text) | json; at most one column is unique.
// Names are letters, digits, _, - and spaces; id, createdAt and updatedAt are reserved.
// A row: {id, createdAt, updatedAt, <column>: value...}; a column a row lacks reads as null.
// Values are checked against their column (numeric and true/false strings are converted, so
// CSV and expression text fit); an unknown column is a 400.
//
// Tables are named by id or by name. Every write is one Writer op, so writes from concurrent runs
// are serialized: two upserts of one key make one row. Limits come from settings
// (dataTables.maxRows per table, dataTables.maxBytes for all tables' values), checked on insert.
class DataTables {
 public:
  static constexpr std::int64_t kMaxRows = 100'000;
  static constexpr std::int64_t kMaxBytes = 256LL << 20;

  DataTables(storage::Database& db, storage::Writer& writer) : db_(db), writer_(writer) {}

  nlohmann::json list();
  nlohmann::json get(const std::string& table);
  nlohmann::json create(const nlohmann::json& body);  // {name, columns}
  // {name?, columns?}. Values of removed columns stay stored but are no longer read; existing
  // values are not re-checked against a changed type.
  nlohmann::json update(const std::string& table, const nlohmann::json& body);
  void remove(const std::string& table);

  // Rows by id, after row `after` (0 = from the start): {items, nextCursor (last id or null)}.
  nlohmann::json rows(const std::string& table, std::int64_t after, std::int64_t limit);
  // Rows whose `column` equals `value` (converted to the column's type), by id, at most `limit`.
  nlohmann::json find(const std::string& table, const std::string& column,
                      const nlohmann::json& value, std::int64_t limit);
  nlohmann::json insert(const std::string& table, const nlohmann::json& values);
  // Every row of `rows` (an array of values) or none: the inserted rows.
  nlohmann::json insert_many(const std::string& table, const nlohmann::json& rows);
  // Updates the row whose unique column equals values[unique] (merging values), else inserts.
  nlohmann::json upsert(const std::string& table, const nlohmann::json& values);
  // Merges `values` into one row (404 if missing) or into every row matching column = value;
  // returns the row / the updated rows.
  nlohmann::json update_row(const std::string& table, std::int64_t row,
                            const nlohmann::json& values);
  nlohmann::json update_where(const std::string& table, const std::string& column,
                              const nlohmann::json& value, const nlohmann::json& values);
  void delete_row(const std::string& table, std::int64_t row);
  nlohmann::json delete_where(const std::string& table, const std::string& column,
                              const nlohmann::json& value);  // the deleted rows

 private:
  storage::Database& db_;
  storage::Writer& writer_;
};

}  // namespace sutra
