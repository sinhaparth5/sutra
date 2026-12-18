#pragma once

#include <cstdint>
#include <optional>
#include <stop_token>
#include <string>

#include <nlohmann/json.hpp>

namespace sutra::llm {

// One chat call with tool use, behind one shape for every provider (the aiAgent node, #94).
//
// A conversation is provider-neutral JSON, so it can be stored and replayed on another provider:
//   {role: "user", content: "..."}
//   {role: "assistant", content: "...", toolCalls: [{id, name, input}]}
//   {role: "tool", results: [{id, name, content: "...", isError}]}
// Tools: [{name, description, inputSchema (JSON Schema of an object)}].
struct Config {
  std::string provider;  // anthropic | openai (or any OpenAI-compatible server) | ollama
  std::string base_url;  // empty: the provider's public default
  std::string api_key;   // unused by ollama
  std::string model;
  std::string system;
  std::int64_t max_tokens = 1024;
  std::optional<double> temperature;
  std::int64_t timeout_ms = 120'000;
};

struct Turn {
  nlohmann::json message;  // the assistant message, as above; toolCalls empty when it answered
  std::int64_t input_tokens = 0;
  std::int64_t output_tokens = 0;
};

// Sends the conversation and returns the model's next message. Retries 429 / 5xx; throws on other
// HTTP errors, a malformed reply or an unknown provider.
Turn chat(const Config& cfg, const nlohmann::json& messages, const nlohmann::json& tools,
          std::stop_token stop = {});

}  // namespace sutra::llm
