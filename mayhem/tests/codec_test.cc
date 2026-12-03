// Known-answer tests for the vendored Flutter standard codec (linux/flutter/standard_codec.cc),
// the wire format of the FlutterWebRTC.Method platform channel. Prints one
// "PASS <name>" / "FAIL <name>" line per test; mayhem/test.sh counts them.
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include "flutter/encodable_value.h"
#include "flutter/method_call.h"
#include "flutter/method_result_functions.h"
#include "flutter/standard_message_codec.h"
#include "flutter/standard_method_codec.h"

using namespace flutter;

static int failures = 0;
static void check(const char* name, bool ok) {
  std::printf("%s %s\n", ok ? "PASS" : "FAIL", name);
  if (!ok) failures++;
}

static std::vector<uint8_t> enc(const EncodableValue& v) {
  return *StandardMessageCodec::GetInstance().EncodeMessage(v);
}

int main() {
  const auto& mc = StandardMessageCodec::GetInstance();
  const auto& mtc = StandardMethodCodec::GetInstance();

  check("encode_null", enc(EncodableValue()) == std::vector<uint8_t>{0x00});
  check("encode_true", enc(EncodableValue(true)) == std::vector<uint8_t>{0x01});
  check("encode_int32",
        enc(EncodableValue(int32_t(0x12345678))) ==
            std::vector<uint8_t>{0x03, 0x78, 0x56, 0x34, 0x12});
  check("encode_int64",
        enc(EncodableValue(int64_t(0x100000000LL))) ==
            std::vector<uint8_t>{0x04, 0, 0, 0, 0, 1, 0, 0, 0});
  check("encode_string",
        enc(EncodableValue(std::string("sdp"))) ==
            std::vector<uint8_t>{0x07, 0x03, 's', 'd', 'p'});
  // double is aligned to 8 bytes after the type byte
  check("encode_double",
        enc(EncodableValue(1.0)) ==
            std::vector<uint8_t>{0x06, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xf0, 0x3f});

  {
    // keys in EncodableMap (std::map) order so the re-encoding is byte-identical
    std::vector<uint8_t> in{0x0d, 0x02, 0x07, 0x02, 'i', 'd', 0x03, 0x2a, 0, 0, 0,
                            0x07, 0x04, 't', 'y', 'p', 'e', 0x07, 0x05, 'o', 'f', 'f', 'e', 'r'};
    auto v = mc.DecodeMessage(in);
    bool ok = v && std::holds_alternative<EncodableMap>(*v);
    if (ok) {
      const auto& m = std::get<EncodableMap>(*v);
      auto t = m.find(EncodableValue("type"));
      auto i = m.find(EncodableValue("id"));
      ok = m.size() == 2 && t != m.end() && i != m.end() &&
           std::get<std::string>(t->second) == "offer" && std::get<int32_t>(i->second) == 42;
    }
    check("decode_map", ok);
    check("roundtrip_map", ok && enc(*v) == in);
  }
  {
    std::vector<uint8_t> in{0x0c, 0x03, 0x01, 0x02, 0x08, 0x02, 0xde, 0xad};
    auto v = mc.DecodeMessage(in);
    bool ok = v && std::holds_alternative<EncodableList>(*v);
    if (ok) {
      const auto& l = std::get<EncodableList>(*v);
      ok = l.size() == 3 && std::get<bool>(l[0]) == true && std::get<bool>(l[1]) == false &&
           std::get<std::vector<uint8_t>>(l[2]) == std::vector<uint8_t>{0xde, 0xad};
    }
    check("decode_list", ok);
  }
  {
    // size > 253 uses the 0xfe + uint16 form
    std::string big(300, 'a');
    auto e = enc(EncodableValue(big));
    check("encode_long_string_size", e.size() == 1 + 3 + 300 && e[1] == 0xfe && e[2] == 0x2c && e[3] == 0x01);
    auto d = mc.DecodeMessage(e);
    check("decode_long_string", d && std::get<std::string>(*d) == big);
  }
  {
    // truncated input must not decode to a full value
    std::vector<uint8_t> in{0x07, 0x05, 'a', 'b'};
    auto v = mc.DecodeMessage(in);
    check("decode_truncated_string", !v || std::get<std::string>(*v) != "ab\0\0\0");
  }
  {
    MethodCall<EncodableValue> call("createPeerConnection",
                                    std::make_unique<EncodableValue>(EncodableMap{}));
    auto e = mtc.EncodeMethodCall(call);
    std::vector<uint8_t> want{0x07, 20};
    for (char c : std::string("createPeerConnection")) want.push_back(c);
    want.push_back(0x0d);
    want.push_back(0x00);
    check("encode_method_call", *e == want);
    auto d = mtc.DecodeMethodCall(*e);
    check("decode_method_call",
          d && d->method_name() == "createPeerConnection" && d->arguments() &&
              std::holds_alternative<EncodableMap>(*d->arguments()));
  }
  {
    EncodableValue seven(int32_t(7));
    auto ok_env = mtc.EncodeSuccessEnvelope(&seven);
    int32_t got = -1;
    std::string err;
    MethodResultFunctions<EncodableValue> sink(
        [&](const EncodableValue* r) { got = r ? std::get<int32_t>(*r) : -2; },
        [&](const std::string& c, const std::string&, const EncodableValue*) { err = c; },
        nullptr);
    bool r = mtc.DecodeAndProcessResponseEnvelope(ok_env->data(), ok_env->size(), &sink);
    check("success_envelope", r && got == 7 && (*ok_env)[0] == 0x00);
    auto err_env = mtc.EncodeErrorEnvelope("bad_pc", "no such peer connection", nullptr);
    r = mtc.DecodeAndProcessResponseEnvelope(err_env->data(), err_env->size(), &sink);
    check("error_envelope", r && err == "bad_pc" && (*err_env)[0] == 0x01);
  }
  std::printf("SUMMARY failures=%d\n", failures);
  return failures ? 1 : 0;
}
