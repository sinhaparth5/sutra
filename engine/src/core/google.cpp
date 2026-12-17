// Google nodes that one declarative request cannot express (nodes/*.json has the rest), and the
// Gmail trigger's poll. All authenticate with a `google` credential through http_send.
#include <openssl/evp.h>

#include <algorithm>
#include <cctype>
#include <format>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "core/nodes.hpp"
#include "runtime/expr.hpp"

namespace sutra {
namespace {

using json = nlohmann::json;

std::string pct(std::string_view s) {
  std::string out;
  for (const char ch : s) {
    const auto c = static_cast<unsigned char>(ch);
    if (std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~')
      out += ch;
    else
      out += std::format("%{:02X}", c);
  }
  return out;
}

struct Google {
  NodeContext& ctx;
  std::stop_token stop;
  std::string credential;
  json call(std::string method, std::string url, json query = json::object(),
            json body = nullptr) const {
    json p = {{"method", std::move(method)},
              {"url", std::move(url)},
              {"query", std::move(query)},
              {"auth", {{"type", "credential"}, {"credential", credential}}}};
    if (!body.is_null()) {
      p["bodyType"] = "json";
      p["body"] = std::move(body);
    }
    return http_send(std::move(p), ctx, stop);
  }
};

std::string cell(const json& v) { return v.is_string() ? v.get<std::string>() : v.dump(); }

// "Sheet1!A3:D9" -> 3 (1 when there is no row number).
int first_row(const std::string& range) {
  auto s = range.substr(range.find('!') == std::string::npos ? 0 : range.find('!') + 1);
  std::erase_if(s, [](char c) { return c == '$'; });
  const auto d = s.find_first_of("0123456789");
  return d == std::string::npos ? 1 : std::stoi(s.substr(d));
}

// values[][] -> one object per row under the header row's names (or the column letters' index
// as "0", "1", ... without one), each with row_number, the row's number in the sheet.
json rows_of(const json& res, bool header) {
  const auto values = res.value("values", json::array());
  const int start = first_row(res.value("range", ""));
  json out = json::array();
  if (values.empty()) return out;
  std::vector<std::string> keys;
  const auto& head = values[0];
  for (std::size_t c = 0; c < head.size(); ++c)
    keys.push_back(header ? cell(head[c]) : std::to_string(c));
  for (std::size_t r = header ? 1 : 0; r < values.size(); ++r) {
    json o = json::object();
    for (std::size_t c = 0; c < std::max(keys.size(), values[r].size()); ++c)
      o[c < keys.size() ? keys[c] : std::to_string(c)] = c < values[r].size() ? values[r][c] : "";
    o["row_number"] = start + static_cast<int>(r);
    out.push_back(std::move(o));
  }
  return out;
}

std::string unbase64(std::string s) {
  std::erase_if(s, [](char c) { return std::isspace(static_cast<unsigned char>(c)); });
  std::ranges::replace(s, '-', '+');  // base64url too
  std::ranges::replace(s, '_', '/');
  while (s.size() % 4) s += '=';
  std::string out(s.size() / 4 * 3, '\0');
  const int n =
      EVP_DecodeBlock(reinterpret_cast<unsigned char*>(out.data()),
                      reinterpret_cast<const unsigned char*>(s.data()), static_cast<int>(s.size()));
  if (n < 0) throw std::runtime_error("data is not base64");
  out.resize(static_cast<std::size_t>(n) - (s.ends_with("==") ? 2 : s.ends_with('=') ? 1 : 0));
  return out;
}

const Items& main_in(const NodeContext& ctx) {
  static const Items none;
  return ctx.inputs.empty() ? none : ctx.inputs[0];
}

Item derived(const json& j, std::size_t i) {
  Item o;
  o.json = j;
  o.paired = PairedItem{.item = static_cast<int>(i), .input = 0};
  return o;
}

}  // namespace

Outputs sheets_read_rows(NodeContext& ctx, std::stop_token stop) {
  expr::Resolver r{ctx, stop};
  Items out;
  const auto& in = main_in(ctx);
  for (std::size_t i = 0; i < in.size(); ++i) {
    const json p = r.resolve(ctx.parameters, in[i], i);
    const Google g{ctx, stop, p.value("credential", "")};
    const auto res = g.call("GET", p.value("baseUrl", "https://sheets.googleapis.com/v4") +
                                       "/spreadsheets/" + pct(p.value("spreadsheetId", "")) +
                                       "/values/" + pct(p.value("range", "Sheet1")));
    for (auto& row : rows_of(res, p.value("headerRow", true))) out.push_back(derived(row, i));
  }
  return {{"main", std::move(out)}};
}

Outputs sheets_update_row(NodeContext& ctx, std::stop_token stop) {
  expr::Resolver r{ctx, stop};
  Items out;
  const auto& in = main_in(ctx);
  for (std::size_t i = 0; i < in.size(); ++i) {
    const json p = r.resolve(ctx.parameters, in[i], i);
    const Google g{ctx, stop, p.value("credential", "")};
    const auto base = p.value("baseUrl", "https://sheets.googleapis.com/v4") + "/spreadsheets/" +
                      pct(p.value("spreadsheetId", "")) + "/values/";
    const auto sheet = p.value("sheet", "Sheet1");
    const auto key = p.value("keyColumn", "");
    const auto values = p.value("values", json::object());
    if (!values.is_object() || !values.contains(key))
      throw std::runtime_error("values must be an object holding the keyColumn \"" + key + "\"");
    // ponytail: one read per item; read once per run if large batches get slow.
    const auto res = g.call("GET", base + pct(sheet));
    const auto table = res.value("values", json::array());
    if (table.empty()) throw std::runtime_error("sheet \"" + sheet + "\" has no header row");
    std::vector<std::string> head;
    for (const auto& h : table[0]) head.push_back(cell(h));
    const auto col = std::ranges::find(head, key);
    if (col == head.end()) throw std::runtime_error("no column \"" + key + "\" in the header row");
    const auto c = static_cast<std::size_t>(col - head.begin());
    const auto want = cell(values[key]);
    std::size_t row = 0;
    for (std::size_t k = 1; k < table.size() && !row; ++k)
      if (c < table[k].size() && cell(table[k][c]) == want) row = k;
    if (!row) throw std::runtime_error("no row where " + key + " = " + want);
    json cells = json::array(), obj = json::object();
    for (std::size_t k = 0; k < head.size(); ++k) {
      cells.push_back(values.contains(head[k]) ? values[head[k]]
                      : k < table[row].size()  ? table[row][k]
                                               : json(""));
      obj[head[k]] = cells.back();
    }
    const int n = first_row(res.value("range", "")) + static_cast<int>(row);
    g.call("PUT", base + pct(sheet + "!A" + std::to_string(n)),
           {{"valueInputOption", "USER_ENTERED"}}, {{"values", {cells}}});
    obj["row_number"] = n;
    out.push_back(derived(obj, i));
  }
  return {{"main", std::move(out)}};
}

Outputs drive_upload(NodeContext& ctx, std::stop_token stop) {
  expr::Resolver r{ctx, stop};
  Items out;
  const auto& in = main_in(ctx);
  for (std::size_t i = 0; i < in.size(); ++i) {
    const json p = r.resolve(ctx.parameters, in[i], i);
    const auto mime = p.value("mimeType", "application/octet-stream");
    json meta = {{"name", p.value("name", "")}, {"mimeType", mime}};
    if (const auto f = p.value("folderId", ""); !f.empty()) meta["parents"] = {f};
    const auto data = unbase64(p.value("data", ""));
    // ponytail: fixed boundary; a file containing this exact line would end its part early.
    const std::string b = "sutra_upload_7f3c9a2e5d1b";
    std::string body = "--" + b + "\r\nContent-Type: application/json; charset=UTF-8\r\n\r\n" +
                       meta.dump() + "\r\n--" + b + "\r\nContent-Type: " + mime + "\r\n\r\n" +
                       data + "\r\n--" + b + "--\r\n";
    json req = {
        {"method", "POST"},
        {"url", p.value("baseUrl", "https://www.googleapis.com/upload/drive/v3") + "/files"},
        {"query",
         {{"uploadType", "multipart"}, {"fields", "id, name, mimeType, size, webViewLink"}}},
        {"auth", {{"type", "credential"}, {"credential", p.value("credential", "")}}},
        {"bodyType", "raw"},
        {"contentType", "multipart/related; boundary=" + b},
        {"body", std::move(body)}};
    out.push_back(derived(http_send(std::move(req), ctx, stop), i));
  }
  return {{"main", std::move(out)}};
}

std::pair<Items, std::string> gmail_poll(const json& params, const std::string& cursor,
                                         NodeContext& ctx, std::stop_token stop) {
  const Google g{ctx, stop, params.value("credential", "")};
  const auto base = params.value("baseUrl", "https://gmail.googleapis.com/gmail/v1") + "/users/me";
  const auto now = [&] { return cell(g.call("GET", base + "/profile")["historyId"]); };
  if (cursor.empty()) return {{}, now()};  // first poll: only mail from here on counts

  std::vector<std::string> ids;
  std::string latest = cursor;
  json q = {{"startHistoryId", cursor}, {"historyTypes", "messageAdded"}};
  for (int page = 0; page < 20; ++page) {
    json h;
    try {
      h = g.call("GET", base + "/history", q);
    } catch (const std::runtime_error& e) {
      // History older than about a week is gone: start again from now.
      if (std::string_view{e.what()}.starts_with("HTTP 404")) return {{}, now()};
      throw;
    }
    for (const auto& rec : h.value("history", json::array()))
      for (const auto& a : rec.value("messagesAdded", json::array())) {
        const auto& m = a["message"];
        const auto labels = m.value("labelIds", json::array());
        if (std::ranges::find(labels, "DRAFT") != labels.end()) continue;
        if (const auto id = m.value("id", ""); std::ranges::find(ids, id) == ids.end())
          ids.push_back(id);
      }
    if (h.contains("historyId")) latest = cell(h["historyId"]);
    if (!h.contains("nextPageToken")) break;
    q["pageToken"] = h["nextPageToken"];
  }
  if (const auto query = params.value("query", ""); !query.empty() && !ids.empty()) {
    // ponytail: history cannot filter, so new ids are kept if they are among the 500 newest
    // matches of the query; fine for a poll every few minutes.
    std::set<std::string> match;
    for (const auto& m : g.call("GET", base + "/messages", {{"q", query}, {"maxResults", 500}})
                             .value("messages", json::array()))
      match.insert(m.value("id", ""));
    std::erase_if(ids, [&](const std::string& id) { return !match.contains(id); });
  }
  Items items;
  for (const auto& id : ids) {
    Item it;
    try {
      it.json = g.call("GET", base + "/messages/" + pct(id), {{"format", "full"}});
    } catch (const std::runtime_error& e) {
      if (std::string_view{e.what()}.starts_with("HTTP 404")) continue;  // deleted since
      throw;
    }
    items.push_back(std::move(it));
  }
  return {std::move(items), latest};
}

}  // namespace sutra
