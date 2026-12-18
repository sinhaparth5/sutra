// POST /assistant and /settings/assistant (#104): the editor's chat assistant. The engine calls
// the provider with the vault's key, so no API key ever reaches the browser.
#include <string>

#include "api_internal.hpp"
#include "core/assistant.hpp"
#include "security/vault.hpp"

namespace sutra::server {

using namespace detail;

namespace {

// credentialId: an anthropicApiKey or openaiApiKey; "" = an Ollama server at baseUrl.
constexpr const char* kKeys[][2] = {{"credentialId", "assistant.credential"},
                                    {"model", "assistant.model"},
                                    {"baseUrl", "assistant.url"}};

constexpr std::int64_t kMaxTokens = 8192;  // per model call; the reply is a whole workflow
constexpr std::int64_t kTimeoutMs = 90'000;

}  // namespace

json Api::assistant_settings() {
  json out = json::object();
  auto r = db_.read();
  for (const auto& [field, key] : kKeys) {
    auto s = r->query("SELECT value FROM settings WHERE key = ?");
    s.bind(std::string{key});
    out[field] = s.step() ? std::string{s.text(0)} : "";
  }
  return out;
}

ApiResponse Api::get_assistant_settings(const Req&) { return reply(assistant_settings()); }

ApiResponse Api::put_assistant_settings(const Req& rq) {
  const auto b = parse_body(rq.body);
  for (const auto& [field, key] : kKeys)
    if (!b.contains(field) || !b[field].is_string())
      throw HttpError{400, "bad_request", std::string{"\""} + field + "\" must be a string"};
  writer_
      .submit([&](storage::Connection& w) {
        for (const auto& [field, key] : kKeys)
          w.query(
               "INSERT INTO settings(key, value) VALUES (?, ?) ON CONFLICT(key) DO UPDATE SET "
               "value = excluded.value")
              .bind(std::string{key}, b[field].get<std::string>())
              .run();
      })
      .get();
  return reply(assistant_settings());
}

// {definition, messages, credentialId?, model?, baseUrl?} -> {reply, proposal, usage}; fields
// left out come from /settings/assistant.
// ponytail: blocks this io thread for up to kTries model calls, like the OAuth token exchange;
// move to a job + WebSocket if long replies starve other requests.
ApiResponse Api::ask_assistant(const Req& rq) {
  const auto b = parse_body(rq.body);
  auto cfg = assistant_settings();
  for (const auto& [field, key] : kKeys)
    if (b.contains(field)) {
      if (!b[field].is_string())
        throw HttpError{400, "bad_request", std::string{"\""} + field + "\" must be a string"};
      cfg[field] = b[field];
    }
  const std::string id = cfg["credentialId"], model = cfg["model"];
  if (model.empty())
    throw HttpError{400, "assistant_not_configured",
                    "choose a model for the assistant in Settings → Assistant"};
  llm::Config c{.provider = "ollama",
                .base_url = cfg["baseUrl"],
                .api_key = "",
                .model = model,
                .system = "",
                .max_tokens = kMaxTokens,
                .temperature = std::nullopt,
                .timeout_ms = kTimeoutMs};

  json credentials = json::array();
  {  // names and types only, stored in clear: never a secret
    auto r = db_.read();
    auto s = r->query("SELECT id, name, type FROM credentials ORDER BY name, id");
    while (s.step())
      credentials.push_back({{"id", s.text(0)}, {"name", s.text(1)}, {"type", s.text(2)}});
  }
  if (!id.empty()) {
    const auto& key = vault_key();  // 503 without a vault, not a 404
    json cred;
    try {
      auto r = db_.read();
      cred = security::load_credential(*r, key, id);
    } catch (const security::DecryptError&) {
      throw;
    } catch (const std::runtime_error&) {
      throw not_found("credential");
    }
    const auto type = cred["type"].get<std::string>();
    if (type != "anthropicApiKey" && type != "openaiApiKey")
      throw HttpError{400, "bad_request",
                      "the assistant needs an Anthropic or OpenAI API key credential"};
    c.provider = type == "anthropicApiKey" ? "anthropic" : "openai";
    c.api_key = cred["data"].value("token", "");
  }

  const auto definition = b.value("definition", json::object());
  try {
    return reply(assistant::ask(c, definition, b.value("messages", json()), credentials));
  } catch (const std::invalid_argument& e) {
    throw HttpError{400, "bad_request", e.what()};
  } catch (const assistant::Invalid& e) {
    throw HttpError{422, "invalid_proposal", e.what(), e.diagnostics};
  } catch (const HttpError&) {
    throw;
  } catch (const std::exception& e) {
    throw HttpError{502, "provider_error", e.what()};
  }
}

}  // namespace sutra::server
