#include "server/telemetry.hpp"

#include <chrono>
#include <format>

namespace sutra::server {

using json = nlohmann::json;

std::string Telemetry::Subscriber::apply(std::string_view message) {
  const auto m = json::parse(message, nullptr, false);
  if (!m.is_object()) return "expected a JSON object";
  const auto type = m.value("type", "");
  if (type != "subscribe" && type != "unsubscribe") return "type must be subscribe or unsubscribe";
  const bool on = type == "subscribe";
  const auto id = [&](const char* key) {
    const auto it = m.find(key);
    return it != m.end() && it->is_string() ? it->get<std::string>() : std::string{};
  };
  const auto exec = id("executionId"), flow = id("workflowId");
  if (exec.empty() == flow.empty()) return "give one of executionId or workflowId";
  std::lock_guard lock{mu};
  if (exec == "*" || flow == "*") {
    all = on;
    return "";
  }
  auto& set = exec.empty() ? workflows : executions;
  const auto& key = exec.empty() ? flow : exec;
  if (on)
    set.insert(key);
  else
    set.erase(key);
  return "";
}

void Telemetry::add(std::weak_ptr<Subscriber> s) {
  std::lock_guard lock{mu_};
  subs_.push_back(std::move(s));
}

Telemetry::Frame Telemetry::frame(std::string_view type, json extra) {
  extra["type"] = type;
  extra["serverTime"] = std::format(
      "{:%FT%TZ}", std::chrono::floor<std::chrono::milliseconds>(std::chrono::system_clock::now()));
  return std::make_shared<const std::string>(
      extra.dump(-1, ' ', false, json::error_handler_t::replace));
}

void Telemetry::publish(const Event& e) {
  std::lock_guard lock{mu_};
  std::erase_if(subs_, [](const auto& w) { return w.expired(); });
  if (subs_.empty()) return;

  Frame f;  // built once, on the first matching subscriber
  const auto build = [&] {
    json j = {{"executionId", e.execution_id}, {"workflowId", e.workflow_id}};
    if (!e.node_id.empty()) j["nodeId"] = e.node_id;
    for (const auto& [k, v] : e.data.items())
      if (k != "logs" && k != "items") j[k] = v;
    if (auto it = j.find("error");
        it != j.end() && it->is_string() && it->get_ref<const std::string&>().size() > 500)
      *it = it->get<std::string>().substr(0, 500);
    return frame(e.type, std::move(j));
  };
  for (const auto& w : subs_) {
    const auto s = w.lock();
    if (!s) continue;
    {
      std::lock_guard sl{s->mu};
      if (!s->all && !s->executions.contains(e.execution_id) &&
          !(!e.workflow_id.empty() && s->workflows.contains(e.workflow_id)))
        continue;
    }
    if (!f) f = build();
    s->send(f);
  }
}

}  // namespace sutra::server
