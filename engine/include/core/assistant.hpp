#pragma once

#include <stop_token>

#include <nlohmann/json.hpp>

#include "core/llm.hpp"

namespace sutra::assistant {

// The editor's chat assistant (#104): turns a request in plain words into a workflow proposal.
//
// definition: the canvas as it stands (a workflow JSON, possibly empty).
// messages: the chat so far, [{role: user|assistant, content}], oldest first; the last is the
//   user's request.
// credentials: [{id, name, type}] the model may put in a node's `credential` (never secrets).
//
// The model answers in text or through one tool, propose_workflow({summary, definition}). A
// proposal that does not parse or validate goes back to the model with the errors, up to
// kTries model calls in all, so only a valid workflow is returned:
//   {reply, proposal: {summary, definition (canonical), warnings: [diagnostic]} | null,
//    usage: {inputTokens, outputTokens}}
// Throws std::invalid_argument for bad messages, Invalid when the model gave up, and whatever
// llm::chat throws for provider errors.
inline constexpr int kTries = 3;

struct Invalid : std::runtime_error {
  Invalid(const std::string& msg, nlohmann::json diagnostics)
      : std::runtime_error(msg), diagnostics(std::move(diagnostics)) {}
  nlohmann::json diagnostics;
};

nlohmann::json ask(const llm::Config& cfg, const nlohmann::json& definition,
                   const nlohmann::json& messages, const nlohmann::json& credentials,
                   std::stop_token stop = {});

// The system prompt: format rules, a compact node catalog, the credentials and the canvas.
std::string system_prompt(const nlohmann::json& definition, const nlohmann::json& credentials);

}  // namespace sutra::assistant
