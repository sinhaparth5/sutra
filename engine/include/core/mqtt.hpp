#pragma once

#include <functional>
#include <memory>
#include <stop_token>
#include <string>
#include <string_view>

#include <nlohmann/json.hpp>

#include "core/runner.hpp"
#include "core/workflow.hpp"

namespace sutra {

// MQTT 3.1.1 over Boost.Asio (core/mqtt.cpp). The mqtt credential is {url: mqtt://host[:1883] |
// mqtts://host[:8883], clientId?, user?, password?}.

// Topic filter match with + (one level) and # (the rest, last level only). Topics starting with $
// match no filter starting with a wildcard.
bool mqtt_match(std::string_view filter, std::string_view topic);

// mqtt node, per item: publishes params.payload (a string as is, anything else as JSON) to
// params.topic with params.qos (0 | 1, waits for PUBACK) and params.retain over one connection.
// Outputs {topic, qos, retain, bytes}.
Outputs mqtt_publish(NodeContext& ctx, std::stop_token stop);

// The active mqttTrigger nodes: one connection per credential, shared by every trigger that uses
// it, subscribed to their topic filters (params.topic, params.qos) and reconnected with backoff
// (1 s doubling to 60 s). Each message that matches a trigger's filter calls `fire` on the hub's
// thread with {topic, payload (parsed when it is JSON, else the string), qos, retain}.
class MqttHub {
 public:
  using Credential = std::function<nlohmann::json(const std::string& id)>;  // {type, data}
  using Fire =
      std::function<void(const std::string& workflow_id, const std::shared_ptr<const Workflow>& wf,
                         const std::string& node_id, Item item)>;
  MqttHub(Credential credential, Fire fire);
  ~MqttHub();
  MqttHub(const MqttHub&) = delete;
  MqttHub& operator=(const MqttHub&) = delete;

  // The workflow's enabled mqttTrigger nodes replace its earlier ones; nullptr removes them.
  // Connections whose filters change reconnect; the rest keep running.
  void set(const std::string& workflow_id, std::shared_ptr<const Workflow> wf);

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace sutra
