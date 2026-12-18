// /credentials: the vault. Secret fields are encrypted at rest and never leave in a response.
#include <algorithm>
#include <string>

#include "api_internal.hpp"
#include "core/mcp.hpp"
#include "core/uuid.hpp"
#include "security/vault.hpp"

namespace sutra::server {

using namespace detail;

namespace {

constexpr std::string_view kMask = "••••";

const security::CredentialType& type_of(const json& type) {
  if (!type.is_string()) throw HttpError{400, "bad_request", "\"type\" must be a string"};
  const auto& name = type.get_ref<const std::string&>();
  const auto* t = security::credential_type(name);
  if (!t) throw HttpError{400, "bad_request", "unknown credential type \"" + name + "\""};
  return *t;
}

// Every key must be a field of the type, every value a string.
void check_data(const security::CredentialType& t, const json& data) {
  if (!data.is_object()) throw HttpError{400, "bad_request", "\"data\" must be an object"};
  for (const auto& [k, v] : data.items()) {
    if (std::ranges::find(t.fields, k, &security::CredentialField::name) == t.fields.end())
      throw HttpError{400, "bad_request", "\"" + k + "\" is not a field of " + std::string{t.type}};
    if (!v.is_string()) throw HttpError{400, "bad_request", "\"" + k + "\" must be a string"};
  }
}

// The response shape: secret values (when set) become ••••.
json masked(json c, std::string_view created, std::string_view updated) {
  const auto& t = type_of(c["type"]);
  for (const auto& f : t.fields) {
    auto& v = c["data"][std::string{f.name}];
    if (v.is_null()) v = "";
    if (f.secret && !v.get<std::string>().empty()) v = kMask;
  }
  c["createdAt"] = created;
  c["updatedAt"] = updated;
  return c;
}

// Workflows whose nodes pick credential `id` (manifest nodes' `credential`, httpRequest's
// auth.credential), so the UI can warn before a delete.
// ponytail: one json_each scan of every definition per credential; index it if lists get slow.
json used_by(storage::Connection& c, const std::string& id) {
  auto s = c.query(
      "SELECT DISTINCT w.id, w.name FROM workflows w, json_each(w.definition_json, '$.nodes') n "
      "WHERE ? IN (json_extract(n.value, '$.parameters.credential'), "
      "json_extract(n.value, '$.parameters.auth.credential')) ORDER BY w.name, w.id");
  s.bind(id);
  auto out = json::array();
  while (s.step()) out.push_back({{"id", s.text(0)}, {"name", s.text(1)}});
  return out;
}

}  // namespace

ApiResponse Api::list_credential_types(const Req&) {
  auto out = json::array();
  for (const auto& t : security::credential_types()) {
    auto fields = json::array();
    for (const auto& f : t.fields) fields.push_back({{"name", f.name}, {"secret", f.secret}});
    out.push_back({{"type", t.type}, {"fields", std::move(fields)}});
  }
  return reply(out);
}

const security::MasterKey& Api::vault_key() const {
  if (!key_) throw HttpError{503, "vault_unavailable", "no encryption key loaded"};
  return *key_;
}

ApiResponse Api::list_credentials(const Req&) {
  const auto& key = vault_key();
  auto r = db_.read();
  auto s = r->query("SELECT id, created_at, updated_at FROM credentials ORDER BY name, id");
  auto out = json::array();
  while (s.step()) {
    const std::string id{s.text(0)};
    out.push_back(masked(security::load_credential(*r, key, id), s.text(1), s.text(2)));
    out.back()["usedBy"] = used_by(*r, id);
  }
  return reply(out);
}

ApiResponse Api::read_credential(const Req& rq) {
  const auto& key = vault_key();
  auto r = db_.read();
  auto s = r->query("SELECT created_at, updated_at FROM credentials WHERE id = ?");
  s.bind(rq.seg[1]);
  if (!s.step()) throw not_found("credential");
  auto c = masked(security::load_credential(*r, key, rq.seg[1]), s.text(0), s.text(1));
  c["usedBy"] = used_by(*r, rq.seg[1]);
  return reply(c);
}

ApiResponse Api::create_credential(const Req& rq) {
  const auto& key = vault_key();
  const auto b = parse_body(rq.body);
  const auto name = b.value("name", json()), type = b.value("type", json());
  if (!name.is_string() || name.get<std::string>().empty())
    throw HttpError{400, "bad_request", "\"name\" must be a non-empty string"};
  const auto& t = type_of(type);
  const auto data = b.value("data", json::object());
  check_data(t, data);

  const auto id = uuid_v7(), at = now_iso();
  const auto sealed = security::seal(key, security::credential_aad(id, t.type), data.dump());
  write(writer_, "credential", [&](storage::Connection& c) {
    c.query(
         "INSERT INTO credentials(id, name, type, key_id, ciphertext, iv, tag, created_at, "
         "updated_at) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?)")
        .bind(id, name.get<std::string>(), t.type, key.id(), std::span{sealed.ciphertext},
              std::span{sealed.iv}, std::span{sealed.tag}, at, at)
        .run();
    return 0u;
  });
  return reply(masked({{"id", id}, {"name", name}, {"type", t.type}, {"data", data}}, at, at), 201);
}

// Body: {name?, data?}. data is merged over the stored fields: an omitted field (or one sent
// back as ••••) keeps its value. The type cannot change.
ApiResponse Api::update_credential(const Req& rq) {
  const auto& key = vault_key();
  const auto b = parse_body(rq.body);
  json cur;
  std::string created;
  {
    auto r = db_.read();
    auto s = r->query("SELECT created_at FROM credentials WHERE id = ?");
    s.bind(rq.seg[1]);
    if (!s.step()) throw not_found("credential");
    created = s.text(0);
    cur = security::load_credential(*r, key, rq.seg[1]);
  }
  const auto& t = type_of(cur["type"]);
  if (b.contains("type") && b["type"] != cur["type"])
    throw HttpError{400, "bad_request", "a credential's type cannot change"};
  if (b.contains("name")) {
    if (!b["name"].is_string() || b["name"].get<std::string>().empty())
      throw HttpError{400, "bad_request", "\"name\" must be a non-empty string"};
    cur["name"] = b["name"];
  }
  const auto data = b.value("data", json::object());
  check_data(t, data);
  for (const auto& [k, v] : data.items())
    if (v != kMask) cur["data"][k] = v;

  const auto at = now_iso();
  const auto sealed =
      security::seal(key, security::credential_aad(rq.seg[1], t.type), cur["data"].dump());
  // ponytail: read-merge-write without a version check; two concurrent PUTs, last one wins.
  write(writer_, "credential", [&](storage::Connection& c) {
    c.query(
         "UPDATE credentials SET name = ?, key_id = ?, ciphertext = ?, iv = ?, tag = ?, "
         "updated_at = ? WHERE id = ?")
        .bind(cur["name"].get<std::string>(), key.id(), std::span{sealed.ciphertext},
              std::span{sealed.iv}, std::span{sealed.tag}, at, rq.seg[1])
        .run();
    auto n = c.query("SELECT changes()");
    n.step();
    return n.int64(0) ? 0u : 404u;
  });
  return reply(masked(std::move(cur), created, at));
}

ApiResponse Api::delete_credential(const Req& rq) {
  if (oauth_) oauth_->revoke(rq.seg[1]);  // google: disconnect at Google too
  write(writer_, "credential", [&](storage::Connection& c) {
    c.query("DELETE FROM credentials WHERE id = ?").bind(rq.seg[1]).run();
    auto s = c.query("SELECT changes()");
    s.step();
    return s.int64(0) ? 0u : 404u;
  });
  return no_content();
}

// Decrypts the credential and checks its secret fields are filled in.
// ponytail: no call to the service; manifests (#58) bring a per-type test request.
ApiResponse Api::test_credential(const Req& rq) {
  const auto& key = vault_key();
  json c;
  try {
    auto r = db_.read();
    c = security::load_credential(*r, key, rq.seg[1]);
  } catch (const security::DecryptError& e) {
    return reply({{"ok", false}, {"message", e.what()}});
  } catch (const std::runtime_error&) {
    throw not_found("credential");
  }
  if (security::oauth_type(c["type"].get<std::string>()) &&
      oauth_) {  // fetch or refresh a token if one is due
    try {
      oauth_->credential(rq.seg[1]);
      return reply({{"ok", true}, {"message", "access token valid"}});
    } catch (const std::exception& e) {
      return reply({{"ok", false}, {"message", e.what()}});
    }
  }
  if (c["type"] == "mcpServer") {  // connect and list its tools
    try {
      const Node n;
      auto ctx = service_ctx(n);
      const auto tools = mcp::Client{rq.seg[1], ctx, std::chrono::seconds{15}}.tools();
      return reply({{"ok", true}, {"message", std::to_string(tools.size()) + " tools"}});
    } catch (const std::exception& e) {
      return reply({{"ok", false}, {"message", e.what()}});
    }
  }
  auto missing = json::array();
  for (const auto& f : type_of(c["type"]).fields)
    if (f.secret && c["data"].value(std::string{f.name}, "").empty()) missing.push_back(f.name);
  if (!missing.empty()) return reply({{"ok", false}, {"message", "missing " + missing.dump()}});
  return reply({{"ok", true}, {"message", "decrypted, all secret fields set"}});
}

// An mcpServer credential's tools, for the MCP node's tool picker and argument form.
// ponytail: blocks this io thread for up to 15 s, like the OAuth token exchange; move it to a
// worker if many editors list tools at once.
ApiResponse Api::mcp_tools(const Req& rq) {
  vault_key();
  const Node n;
  auto ctx = service_ctx(n);
  try {
    return reply({{"tools", mcp::Client{rq.seg[1], ctx, std::chrono::seconds{15}}.tools()}});
  } catch (const security::DecryptError&) {
    throw;
  } catch (const std::exception& e) {
    const std::string msg = e.what();
    if (msg == "credential " + rq.seg[1] + " not found") throw not_found("credential");
    throw HttpError{502, "mcp_error", msg};
  }
}

// ?credentialId&redirectUri -> {url}. The UI passes <its origin>/oauth2/callback as redirectUri;
// it must also be registered with the provider.
ApiResponse Api::oauth2_auth_url(const Req& rq) {
  vault_key();
  if (!oauth_) throw HttpError{503, "vault_unavailable", "no OAuth2 coordinator"};
  const auto id = param(rq.query, "credentialId"), redirect = param(rq.query, "redirectUri");
  if (id.empty() || redirect.empty())
    throw HttpError{400, "bad_request", "credentialId and redirectUri are required"};
  try {
    return reply({{"url", oauth_->auth_url(id, redirect)}});
  } catch (const std::invalid_argument& e) {
    throw HttpError{400, "bad_request", e.what()};
  } catch (const security::DecryptError&) {
    throw;
  } catch (const std::runtime_error&) {
    throw not_found("credential");
  }
}

WebhookReply Api::oauth2_callback(std::string_view query) {
  const auto page = [](unsigned status, const std::string& msg) {
    std::string esc;
    for (const char c : msg)
      esc += c == '<' ? "&lt;" : c == '>' ? "&gt;" : c == '&' ? "&amp;" : std::string(1, c);
    return WebhookReply{.status = status,
                        .content_type = "text/html; charset=utf-8",
                        .headers = {{"Cache-Control", "no-store"}},
                        .body = "<!doctype html><title>sutra</title><p>" + esc + "</p>"};
  };
  if (!oauth_) return page(503, "The credential vault is not available.");
  if (const auto err = param(query, "error"); !err.empty())
    return page(400, "The provider refused: " + err + " " + param(query, "error_description"));
  try {
    const auto name = oauth_->callback(param(query, "state"), param(query, "code"));
    return page(200, "Connected \"" + name + "\". You can close this window.");
  } catch (const std::invalid_argument& e) {
    return page(400, e.what());
  } catch (const std::exception& e) {
    log::warn("oauth2 callback: {}", e.what());
    return page(502, e.what());
  }
}

}  // namespace sutra::server
