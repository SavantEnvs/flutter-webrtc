// Fuzz harness for the remote-peer-controlled strings of the "FlutterWebRTC.Method" channel: the
// session description (SDP) and ICE candidate lines an app receives from its signaling server and
// passes, unchanged, to setRemoteDescription / setLocalDescription / addCandidate. They go through
// FlutterWebRTC::HandleMethodCall (flutter_webrtc.cc description/candidate checks) into
// flutter_peerconnection.cc and libwebrtc's SDP and candidate parsers.
//
// Input: byte 0 = options, then the SDP text, a 0x00 byte, then candidate lines separated by '\n'.
//   bits 0-1: description type (offer / answer / pranswer / rollback)
//   bit 2:    set it as the local (1) or remote (0) description
// Each input creates its own peer connection through the channel and closes + disposes it at the
// end (see channel_fixture.h for the state kept across inputs).
#include "channel_fixture.h"

using namespace fw_fixture;

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
  static bool initialized = (Init(), true);
  (void)initialized;
  if (size < 1) return 0;
  static const char* kTypes[] = {"offer", "answer", "pranswer", "rollback"};
  const uint8_t opts = data[0];
  const std::string type = kTypes[opts & 3];
  const bool local = opts & 4;

  const char* text = reinterpret_cast<const char*>(data + 1);
  const size_t text_len = size - 1;
  const char* nul = static_cast<const char*>(memchr(text, 0, text_len));
  std::string sdp(text, nul ? size_t(nul - text) : text_len);
  std::vector<std::string> candidates;
  if (nul) {
    std::string rest(nul + 1, text + text_len);
    size_t pos = 0;
    while (pos <= rest.size() && candidates.size() < 16) {
      size_t nl = rest.find('\n', pos);
      if (nl == std::string::npos) nl = rest.size();
      candidates.push_back(rest.substr(pos, nl - pos));
      pos = nl + 1;
    }
  }

  auto ids = std::make_shared<Ids>();
  Call("createPeerConnection",
       EncodableMap{{EncodableValue("configuration"), EncodableValue(EncodableMap{})},
                    {EncodableValue("constraints"), EncodableValue(EncodableMap{})}},
       ids);
  std::string pc;
  {
    std::lock_guard<std::mutex> l(ids->mu);
    if (ids->pcs.empty()) abort();  // createPeerConnection with an empty config always succeeds
    pc = ids->pcs[0];
  }
  const EncodableValue pc_key("peerConnectionId");

  Call(local ? "setLocalDescription" : "setRemoteDescription",
       EncodableMap{{pc_key, EncodableValue(pc)},
                    {EncodableValue("description"),
                     EncodableValue(EncodableMap{{EncodableValue("sdp"), EncodableValue(sdp)},
                                                 {EncodableValue("type"), EncodableValue(type)}})}},
       ids);
  for (size_t i = 0; i < candidates.size(); i++) {
    Call("addCandidate",
         EncodableMap{{pc_key, EncodableValue(pc)},
                      {EncodableValue("candidate"),
                       EncodableValue(EncodableMap{
                           {EncodableValue("candidate"), EncodableValue(candidates[i])},
                           {EncodableValue("sdpMid"), EncodableValue(std::to_string(i % 3))},
                           {EncodableValue("sdpMLineIndex"), EncodableValue(int32_t(i % 3))}})}},
         ids);
  }
  EncodableMap constraints{{EncodableValue("mandatory"), EncodableValue(EncodableMap{})},
                           {EncodableValue("optional"), EncodableValue(EncodableList{})}};
  Call(local ? "createOffer" : "createAnswer",
       EncodableMap{{pc_key, EncodableValue(pc)}, {EncodableValue("constraints"), EncodableValue(constraints)}},
       ids);
  Call(local ? "getLocalDescription" : "getRemoteDescription", EncodableMap{{pc_key, EncodableValue(pc)}}, ids);
  Call("getTransceivers", EncodableMap{{pc_key, EncodableValue(pc)}}, ids);
  Call("getStats", EncodableMap{{pc_key, EncodableValue(pc)}}, ids);

  TearDown(ids);
  return 0;
}
