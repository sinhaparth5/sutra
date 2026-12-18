#include "core/llm.hpp"

#include <stdexcept>

#include "core/nodes.hpp"

namespace sutra::llm {

namespace {

using json = nlohmann::json;

std::string text_of(const json& m) {
  const auto it = m.find("content");
  return it != m.end() && it->is_string() ? it->get<std::string>() : "";
}

const json& calls_of(const json& m) {
  static const json kNone = json::array();
  const auto it = m.find("toolCalls");
  return it != m.end() && it->is_array() ? *it : kNone;
}

// --- Anthropic Messages -------------------------------------------------------------------------

json anthropic_body(const Config& cfg, const json& messages, const json& tools) {
  json msgs = json::array();
  for (const auto& m : messages) {
    const auto role = m.value("role", "");
    if (role == "user") {
      msgs.push_back({{"role", "user"}, {"content", text_of(m)}});
    } else if (role == "assistant") {
      json content = json::array();
      const auto text = text_of(m);
      if (!text.empty() || calls_of(m).empty())
        content.push_back({{"type", "text"}, {"text", text}});
      for (const auto& c : calls_of(m))
        content.push_back(
            {{"type", "tool_use"}, {"id", c["id"]}, {"name", c["name"]}, {"input", c["input"]}});
      msgs.push_back({{"role", "assistant"}, {"content", std::move(content)}});
    } else if (role == "tool") {
      json content = json::array();
      for (const auto& r : m.value("results", json::array()))
        content.push_back({{"type", "tool_result"},
                           {"tool_use_id", r["id"]},
                           {"content", r.value("content", "")},
                           {"is_error", r.value("isError", false)}});
      msgs.push_back({{"role", "user"}, {"content", std::move(content)}});
    }
  }
  json body = {{"model", cfg.model}, {"max_tokens", cfg.max_tokens}, {"messages", std::move(msgs)}};
  if (!cfg.system.empty()) body["system"] = cfg.system;
  if (cfg.temperature) body["temperature"] = *cfg.temperature;
  if (!tools.empty()) {
    json t = json::array();
    for (const auto& tool : tools)
      t.push_back({{"name", tool["name"]},
                   {"description", tool.value("description", "")},
                   {"input_schema", tool["inputSchema"]}});
    body["tools"] = std::move(t);
  }
  return body;
}

Turn anthropic_turn(const json& res) {
  Turn t{.message = {{"role", "assistant"}, {"content", ""}, {"toolCalls", json::array()}}};
  std::string text;
  for (const auto& b : res.at("content")) {
    const auto type = b.value("type", "");
    if (type == "text") text += b.value("text", "");
    if (type == "tool_use")
      t.message["toolCalls"].push_back({{"id", b.at("id")},
                                        {"name", b.at("name")},
                                        {"input", b.value("input", json::object())}});
  }
  t.message["content"] = std::move(text);
  const auto usage = res.value("usage", json::object());
  t.input_tokens = usage.value("input_tokens", std::int64_t{0});
  t.output_tokens = usage.value("output_tokens", std::int64_t{0});
  return t;
}

// --- OpenAI chat completions and Ollama /api/chat (the same shape, apart from the details) -----

json openai_tools(const json& tools) {
  json t = json::array();
  for (const auto& tool : tools)
    t.push_back({{"type", "function"},
                 {"function",
                  {{"name", tool["name"]},
                   {"description", tool.value("description", "")},
                   {"parameters", tool["inputSchema"]}}}});
  return t;
}

json openai_messages(const Config& cfg, const json& messages, bool ollama) {
  json msgs = json::array();
  if (!cfg.system.empty()) msgs.push_back({{"role", "system"}, {"content", cfg.system}});
  for (const auto& m : messages) {
    const auto role = m.value("role", "");
    if (role == "user") {
      msgs.push_back({{"role", "user"}, {"content", text_of(m)}});
    } else if (role == "assistant") {
      json a = {{"role", "assistant"}, {"content", text_of(m)}};
      if (!calls_of(m).empty()) {
        json calls = json::array();
        for (const auto& c : calls_of(m)) {
          // OpenAI takes the arguments as a JSON string, Ollama as the object.
          if (ollama)
            calls.push_back({{"function", {{"name", c["name"]}, {"arguments", c["input"]}}}});
          else
            calls.push_back(
                {{"id", c["id"]},
                 {"type", "function"},
                 {"function", {{"name", c["name"]}, {"arguments", c["input"].dump()}}}});
        }
        a["tool_calls"] = std::move(calls);
        if (!ollama && a["content"] == "") a["content"] = nullptr;
      }
      msgs.push_back(std::move(a));
    } else if (role == "tool") {
      for (const auto& r : m.value("results", json::array())) {
        json t = {{"role", "tool"}, {"content", r.value("content", "")}};
        if (ollama)
          t["tool_name"] = r["name"];
        else
          t["tool_call_id"] = r["id"];
        msgs.push_back(std::move(t));
      }
    }
  }
  return msgs;
}

Turn openai_turn(const json& msg, bool ollama) {
  Turn t{.message = {
             {"role", "assistant"},
             {"content",
              msg.value("content", json("")).is_string() ? msg["content"].get<std::string>() : ""},
             {"toolCalls", json::array()}}};
  std::size_t n = 0;
  for (const auto& c : msg.value("tool_calls", json::array())) {
    const auto& f = c.at("function");
    json input = f.value("arguments", json::object());
    if (input.is_string()) {
      // Left as the string when it is not JSON: the agent answers it with an error result.
      auto parsed = json::parse(input.get<std::string>(), nullptr, false);
      if (!parsed.is_discarded()) input = std::move(parsed);
    }
    const json id = ollama || !c.contains("id") ? json("call_" + std::to_string(n)) : c["id"];
    t.message["toolCalls"].push_back({{"id", id}, {"name", f.at("name")}, {"input", input}});
    ++n;
  }
  return t;
}

json post(const std::string& url, json headers, json body, const Config& cfg,
          std::stop_token stop) {
  return http_fetch({{"method", "POST"},
                     {"url", url},
                     {"headers", std::move(headers)},
                     {"bodyType", "json"},
                     {"body", std::move(body)},
                     {"timeoutMs", cfg.timeout_ms},
                     {"maxTries", 3},
                     {"retryNonIdempotent", true}},
                    stop);
}

std::string base(const Config& cfg, const char* fallback) {
  auto b = cfg.base_url.empty() ? std::string{fallback} : cfg.base_url;
  while (b.ends_with('/')) b.pop_back();
  return b;
}

}  // namespace

Turn chat(const Config& cfg, const json& messages, const json& tools, std::stop_token stop) {
  try {
    if (cfg.provider == "anthropic") {
      return anthropic_turn(post(base(cfg, "https://api.anthropic.com") + "/v1/messages",
                                 {{"x-api-key", cfg.api_key}, {"anthropic-version", "2023-06-01"}},
                                 anthropic_body(cfg, messages, tools), cfg, stop));
    }
    if (cfg.provider == "openai") {
      json body = {{"model", cfg.model},
                   {"messages", openai_messages(cfg, messages, false)},
                   {"max_completion_tokens", cfg.max_tokens}};
      if (cfg.temperature) body["temperature"] = *cfg.temperature;
      if (!tools.empty()) body["tools"] = openai_tools(tools);
      const auto res =
          post(base(cfg, "https://api.openai.com/v1") + "/chat/completions",
               {{"authorization", "Bearer " + cfg.api_key}}, std::move(body), cfg, stop);
      auto t = openai_turn(res.at("choices").at(0).at("message"), false);
      const auto usage = res.value("usage", json::object());
      t.input_tokens = usage.value("prompt_tokens", std::int64_t{0});
      t.output_tokens = usage.value("completion_tokens", std::int64_t{0});
      return t;
    }
    if (cfg.provider == "ollama") {
      json options = {{"num_predict", cfg.max_tokens}};
      if (cfg.temperature) options["temperature"] = *cfg.temperature;
      json body = {{"model", cfg.model},
                   {"messages", openai_messages(cfg, messages, true)},
                   {"stream", false},
                   {"options", std::move(options)}};
      if (!tools.empty()) body["tools"] = openai_tools(tools);
      const auto res = post(base(cfg, "http://localhost:11434") + "/api/chat", json::object(),
                            std::move(body), cfg, stop);
      auto t = openai_turn(res.at("message"), true);
      t.input_tokens = res.value("prompt_eval_count", std::int64_t{0});
      t.output_tokens = res.value("eval_count", std::int64_t{0});
      return t;
    }
  } catch (const json::exception& e) {
    throw std::runtime_error(cfg.provider + " replied in an unexpected shape: " + e.what());
  }
  throw std::runtime_error("provider must be anthropic, openai or ollama");
}

}  // namespace sutra::llm
