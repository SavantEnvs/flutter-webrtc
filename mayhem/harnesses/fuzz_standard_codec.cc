// Fuzz harness for the Flutter StandardMessageCodec / StandardMethodCodec vendored in
// linux/flutter/standard_codec.cc. These decoders turn every platform-channel message the
// Dart side (or anything able to post on the "FlutterWebRTC.Method" channel) sends into
// EncodableValues before FlutterWebRTC::HandleMethodCall sees them.
//
// Byte 0 selects the public entry point; the rest is the wire message:
//   0: StandardMessageCodec::DecodeMessage, then re-encode, re-decode and re-encode again
//   1: StandardMethodCodec::DecodeMethodCall, then EncodeMethodCall + decode again
//   2: StandardMethodCodec::DecodeAndProcessResponseEnvelope into a MethodResultFunctions sink
// No state is kept across inputs (the codec singletons are stateless).
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <memory>
#include <string>
#include <vector>

#include "flutter/encodable_value.h"
#include "flutter/method_call.h"
#include "flutter/method_result_functions.h"
#include "flutter/standard_message_codec.h"
#include "flutter/standard_method_codec.h"

using flutter::EncodableValue;

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
  if (size < 1) return 0;
  const uint8_t mode = data[0] % 3;
  const uint8_t* msg = data + 1;
  const size_t len = size - 1;

  switch (mode) {
    case 0: {
      const auto& codec = flutter::StandardMessageCodec::GetInstance();
      std::unique_ptr<EncodableValue> v = codec.DecodeMessage(msg, len);
      if (!v) break;
      auto enc1 = codec.EncodeMessage(*v);
      // Round-trip the value through the encoder and decoder again so both directions stay
      // covered. A mismatch is not treated as a crash: the encoding is known not to be stable
      // (WriteVector writes no alignment padding for an EMPTY typed list while ReadVector always
      // reads it), which is recorded as an upstream finding instead of an abort here.
      std::unique_ptr<EncodableValue> v2 = codec.DecodeMessage(*enc1);
      if (v2) {
        auto enc2 = codec.EncodeMessage(*v2);
        volatile size_t sink = enc2->size() + enc1->size();
        (void)sink;
      }
      break;
    }
    case 1: {
      const auto& codec = flutter::StandardMethodCodec::GetInstance();
      auto call = codec.DecodeMethodCall(msg, len);
      if (!call) break;
      auto enc = codec.EncodeMethodCall(*call);
      auto call2 = codec.DecodeMethodCall(*enc);
      volatile size_t sink = call2 ? call2->method_name().size() : 0;
      (void)sink;
      break;
    }
    case 2: {
      const auto& codec = flutter::StandardMethodCodec::GetInstance();
      size_t seen = 0;
      flutter::MethodResultFunctions<EncodableValue> sink(
          [&seen](const EncodableValue* r) { seen += r ? r->index() : 0; },
          [&seen](const std::string& code, const std::string& message,
                  const EncodableValue* details) {
            seen += code.size() + message.size() + (details ? 1 : 0);
          },
          [&seen]() { seen++; });
      codec.DecodeAndProcessResponseEnvelope(msg, len, &sink);
      break;
    }
  }
  return 0;
}
