#pragma once

#include <sstream>
#include <string>

namespace esphome::esp32_remote_pairing {

struct Peer {
  bool paired{false};
  bool connected{false};
  std::string name;
  std::string address;
  std::string transport;
};

struct Operation {
  std::string role;
  std::string state;
  std::string error;
};

inline bool blocks_changes(const Operation &operation) {
  return operation.state == "pairing" || operation.state == "unpairing";
}

inline Operation input_operation(const char *role, const Peer &peer, bool pairing,
                                 bool forgetting, bool searching, const std::string &error) {
  if (forgetting)
    return {role, "unpairing", ""};
  if (peer.connected)
    return {};
  if (pairing)
    return {role, peer.paired ? "connecting" : "pairing", ""};
  if (!error.empty())
    return {role, peer.paired ? "connection_failed" : "pairing_failed", error};
  return searching ? Operation{role, "searching", ""} : Operation{};
}

// Both HTTP backends publish these facts. Browser code never infers a bond
// from a displayed address, or constructs a second lifecycle from legacy fields.
template<typename Escape>
std::string json(const Peer &target, const Peer &universal, const Operation &operation, Escape escape) {
  std::ostringstream out;
  out << "\"relationships\":{";
  const auto peer = [&](const char *role, const Peer &value) {
    const bool known = value.paired || value.connected;
    out << '"' << role << "\":{\"state\":\""
        << (value.connected ? "connected" : known ? "disconnected" : "unpaired")
        << "\",\"peer\":{\"name\":\"" << escape(known ? value.name : "")
        << "\",\"address\":\"" << escape(known ? value.address : "")
        << "\",\"transport\":\"" << escape(known ? value.transport : "")
        << "\"},\"pair_available\":" << (!known && !blocks_changes(operation) ? "true" : "false") << '}';
  };
  peer("target_device", target);
  out << ',';
  peer("universal_remote", universal);
  out << "},\"pairing_operation\":{\"role\":\"" << escape(operation.role)
      << "\",\"state\":\"" << escape(operation.state)
      << "\",\"error\":\"" << escape(operation.error) << "\"}";
  return out.str();
}

}  // namespace esphome::esp32_remote_pairing
