// Fuzz harness for the "FlutterWebRTC.Method" platform channel: the binary StandardMethodCodec
// messages the Dart side posts are decoded by the channel and dispatched to
// FlutterWebRTC::HandleMethodCall (common/cpp/src/*.cc), which drives the prebuilt libwebrtc.
//
// The harness plays the Flutter engine: a fake BinaryMessenger keeps the channel handlers, a fake
// TextureRegistrar and an inline TaskRunner stand in for the GTK embedder.
//
// Input: a sequence of records [u16 little-endian length][method-call message]. Each message is
// decoded with the channel's own codec; any string value "$0".."$9" inside its arguments is
// replaced by the n-th id (peerConnectionId, streamId, trackId, ...) returned in an earlier reply
// of this input, then the message is re-encoded and posted on the channel. Before the records,
// every input starts with a createPeerConnection call, so "$0" is always a live peer connection.
//
// State kept across inputs on purpose: the FlutterWebRTC instance, its libwebrtc factory (built once
// with the default field trials, so initialize{enableWARP,...} is a no-op for every input) and the
// private PulseAudio server; libwebrtc cannot be initialised and terminated per input. Everything an
// input creates or changes is undone at its end (channel_fixture.h TearDown): its frame cryptors,
// key providers, data packet cryptors and video renderers are disposed through the channel, every
// registered media stream and peer connection is disposed and closed, the remaining
// FlutterWebRTCBase maps (tracks, video sources and capturers, renderers, data-channel and
// peer-connection observers, key providers) are emptied, the log sink an input may install is
// removed and audio device selection goes back to index 0.
#include "channel_fixture.h"

using namespace fw_fixture;

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
  // Lazy so the -standalone reproducer (which has no LLVMFuzzerInitialize call) works too.
  static bool initialized = (Init(), true);
  (void)initialized;
  auto ids = std::make_shared<Ids>();
  Call("createPeerConnection",
       EncodableMap{{EncodableValue("configuration"), EncodableValue(EncodableMap{})},
                    {EncodableValue("constraints"), EncodableValue(EncodableMap{})}},
       ids);

  size_t off = 0;
  while (off + 2 <= size) {
    size_t len = data[off] | (size_t(data[off + 1]) << 8);
    off += 2;
    if (len > size - off) len = size - off;
    auto call = Codec().DecodeMethodCall(data + off, len);
    off += len;
    if (!call) continue;
    // Every method of the Dart API (lib/src/native/*.dart) passes a map or null as arguments.
    EncodableValue args = call->arguments() ? *call->arguments() : EncodableValue();
    if (!std::holds_alternative<EncodableMap>(args) && !args.IsNull()) continue;
    Substitute(&args, ids.get());
    flutter::MethodCall<EncodableValue> fixed(call->method_name(),
                                              std::make_unique<EncodableValue>(std::move(args)));
    Post(*Codec().EncodeMethodCall(fixed), ids);
  }

  TearDown(ids);
  return 0;
}
