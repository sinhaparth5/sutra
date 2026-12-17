// Triggers beyond Gmail (google.cpp): the RSS/Atom poll, and the GitHub and Telegram webhooks
// that activating a workflow registers with the service.
#include <algorithm>
#include <set>
#include <stdexcept>
#include <string>
#include <utility>

#include <pugixml.hpp>

#include "core/nodes.hpp"

namespace sutra {
namespace {

using json = nlohmann::json;

std::string text(const pugi::xml_node& n, const char* child) { return n.child(child).text().get(); }

// RSS 2.0 <item>s or Atom <entry>s as {id, title, link, published, summary}, in feed order.
json feed_entries(const std::string& xml) {
  pugi::xml_document doc;
  if (!doc.load_string(xml.c_str())) throw std::runtime_error("the feed is not valid XML");
  json out = json::array();
  for (const auto& i : doc.child("rss").child("channel").children("item")) {
    json e = {{"title", text(i, "title")},
              {"link", text(i, "link")},
              {"published", text(i, "pubDate")},
              {"summary", text(i, "description")}};
    const auto guid = text(i, "guid");
    e["id"] = guid.empty() ? e["link"].get<std::string>() : guid;
    out.push_back(std::move(e));
  }
  for (const auto& i : doc.child("feed").children("entry")) {
    std::string link;
    for (const auto& l : i.children("link"))
      if (const std::string rel = l.attribute("rel").value(); rel.empty() || rel == "alternate") {
        link = l.attribute("href").value();
        break;
      }
    const auto published = text(i, "published"), summary = text(i, "summary");
    const auto id = text(i, "id");
    out.push_back({{"id", id.empty() ? link : id},
                   {"title", text(i, "title")},
                   {"link", link},
                   {"published", published.empty() ? text(i, "updated") : published},
                   {"summary", summary.empty() ? text(i, "content") : summary}});
  }
  return out;
}

}  // namespace

std::pair<Items, std::string> rss_poll(const json& params, const std::string& cursor,
                                       std::stop_token stop) {
  const auto res = http_fetch(
      {{"method", "GET"}, {"url", params.value("url", "")}, {"responseFormat", "text"}}, stop);
  const auto entries = feed_entries(res.value("data", ""));
  json ids = json::array();
  for (const auto& e : entries) ids.push_back(e["id"]);
  Items items;
  if (!cursor.empty()) {
    const auto seen = json::parse(cursor).get<std::set<std::string>>();
    for (const auto& e : entries)
      if (!seen.contains(e["id"].get<std::string>()))
        items.push_back({.json = e, .binary = {}, .paired = {}});
    std::ranges::reverse(items);  // feeds list newest first; runs see oldest first
  }
  // ponytail: the cursor is the ids now in the feed, so an entry that drops out and comes back
  // fires again.
  return {std::move(items), ids.dump()};
}

void github_hook(bool on, const json& p, const std::string& url, const std::string& secret,
                 NodeContext& ctx, std::stop_token stop) {
  const auto hooks = p.value("baseUrl", "https://api.github.com") + "/repos/" +
                     p.value("owner", "") + "/" + p.value("repo", "") + "/hooks";
  const auto send = [&](const char* method, const std::string& to, json query, json body) {
    json r = {{"method", method},
              {"url", to},
              {"query", std::move(query)},
              {"headers",
               {{"Accept", "application/vnd.github+json"}, {"X-GitHub-Api-Version", "2022-11-28"}}},
              {"auth", {{"type", "credential"}, {"credential", p.value("credential", "")}}}};
    if (!body.is_null()) {
      r["bodyType"] = "json";
      r["body"] = std::move(body);
    }
    return http_send(std::move(r), ctx, stop);
  };
  std::string id;  // ours: the hook posting to url. ponytail: looks at the first 100 hooks only.
  for (const auto& h : send("GET", hooks, {{"per_page", "100"}}, nullptr).value("data", json{}))
    if (h.contains("config") && h["config"].value("url", "") == url) id = h["id"].dump();
  if (!on) {
    if (!id.empty()) send("DELETE", hooks + "/" + id, json::object(), nullptr);
    return;
  }
  json body = {
      {"active", true},
      {"events", p.value("events", json::array({"push"}))},
      {"config",
       {{"url", url}, {"content_type", "json"}, {"secret", secret}, {"insecure_ssl", "0"}}}};
  if (id.empty()) body["name"] = "web";
  send(id.empty() ? "POST" : "PATCH", id.empty() ? hooks : hooks + "/" + id, json::object(),
       std::move(body));
}

void telegram_hook(bool on, const json& p, const std::string& url, const std::string& secret,
                   NodeContext& ctx, std::stop_token stop) {
  if (!ctx.credential)
    throw std::runtime_error("credentials need the vault: run under sutra serve");
  const auto token = ctx.credential(p.value("credential", ""), "")["data"].value("token", "");
  json r = {{"method", "POST"},
            {"url", p.value("baseUrl", "https://api.telegram.org") + "/bot" + token +
                        (on ? "/setWebhook" : "/deleteWebhook")},
            {"bodyType", "json"},
            {"body", json::object()}};
  if (on)
    r["body"] = {{"url", url},
                 {"secret_token", secret},
                 {"allowed_updates", p.value("updates", json::array())}};
  http_fetch(r, stop);  // Telegram answers an error as HTTP 4xx, which throws
}

}  // namespace sutra
