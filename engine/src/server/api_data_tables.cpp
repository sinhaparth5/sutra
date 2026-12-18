// /data-tables (#86): Data Tables over REST. core/data_tables does the work and throws
// DataTableError, which Api::handle turns into the error response.
#include <charconv>
#include <string>

#include "api_internal.hpp"

namespace sutra::server {

using namespace detail;

namespace {
std::int64_t row_id(const std::string& s) {
  std::int64_t n = 0;
  if (std::from_chars(s.data(), s.data() + s.size(), n).ptr != s.data() + s.size() || n < 1)
    throw not_found("row");
  return n;
}
}  // namespace

ApiResponse Api::list_data_tables(const Req&) { return reply({{"items", tables_.list()}}); }

ApiResponse Api::create_data_table(const Req& rq) {
  return reply(tables_.create(parse_body(rq.body)), 201);
}

ApiResponse Api::read_data_table(const Req& rq) { return reply(tables_.get(rq.seg[1])); }

ApiResponse Api::update_data_table(const Req& rq) {
  return reply(tables_.update(rq.seg[1], parse_body(rq.body)));
}

ApiResponse Api::delete_data_table(const Req& rq) {
  tables_.remove(rq.seg[1]);
  return no_content();
}

ApiResponse Api::list_data_rows(const Req& rq) {
  const auto cursor = param(rq.query, "cursor");  // id of the last row seen
  return reply(tables_.rows(rq.seg[1], cursor.empty() ? 0 : row_id(cursor), limit_param(rq.query)));
}

ApiResponse Api::create_data_rows(const Req& rq) {
  const auto b = parse_body(rq.body);
  return reply({{"items", tables_.insert_many(rq.seg[1], b.value("rows", json{}))}}, 201);
}

ApiResponse Api::update_data_row(const Req& rq) {
  const auto b = parse_body(rq.body);
  return reply(tables_.update_row(rq.seg[1], row_id(rq.seg[3]), b.value("values", json{})));
}

ApiResponse Api::delete_data_row(const Req& rq) {
  tables_.delete_row(rq.seg[1], row_id(rq.seg[3]));
  return no_content();
}

}  // namespace sutra::server
