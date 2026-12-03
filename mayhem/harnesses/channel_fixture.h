// Shared fixture for the FlutterWebRTC.Method channel harnesses (fuzz_method_channel.cc,
// fuzz_sdp.cc): plays the Flutter engine around FlutterWebRTC::HandleMethodCall. Include it from
// exactly one translation unit per binary (it defines ReplyManager).
#pragma once
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <cstddef>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "flutter/method_result_functions.h"
#include "flutter_common.h"
#include "flutter_webrtc.h"
#include "task_runner.h"

#include <poll.h>
#include <signal.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <sys/un.h>
#include <unistd.h>

extern char** environ;

using flutter::BinaryMessageHandler;
using flutter::BinaryReply;

// ReplyManager lives in linux/flutter/core_implementations.cc, which needs the GTK embedder; this is
// the same implementation minus the engine.
namespace flutter {
namespace internal {
ReplyManager::ReplyManager(BinaryReply reply_handler) : reply_handler_(std::move(reply_handler)) {}
ReplyManager::~ReplyManager() {}
void ReplyManager::SendResponseData(const std::vector<uint8_t>* data) {
  if (!reply_handler_) return;
  const uint8_t* message = data && !data->empty() ? data->data() : nullptr;
  size_t message_size = data ? data->size() : 0;
  reply_handler_(message, message_size);
  reply_handler_ = nullptr;
}
}  // namespace internal
}  // namespace flutter

namespace fw_fixture {

class FakeMessenger : public flutter::BinaryMessenger {
 public:
  void Send(const std::string&, const uint8_t*, size_t, BinaryReply) const override {}
  void SetMessageHandler(const std::string& channel, BinaryMessageHandler handler) override {
    std::lock_guard<std::mutex> l(mu_);
    if (handler)
      handlers_[channel] = std::move(handler);
    else
      handlers_.erase(channel);
  }
  BinaryMessageHandler Get(const std::string& channel) {
    std::lock_guard<std::mutex> l(mu_);
    auto it = handlers_.find(channel);
    return it == handlers_.end() ? nullptr : it->second;
  }

 private:
  std::mutex mu_;
  std::map<std::string, BinaryMessageHandler> handlers_;
};

class FakeTextures : public flutter::TextureRegistrar {
 public:
  int64_t RegisterTexture(flutter::TextureVariant*) override { return ++next_; }
  bool MarkTextureFrameAvailable(int64_t) override { return true; }
  bool UnregisterTexture(int64_t) override { return true; }

 private:
  int64_t next_ = 0;
};

class InlineTaskRunner : public TaskRunner {
 public:
  void EnqueueTask(TaskClosure task) override { task(); }
};

// FlutterWebRTC with access to the protected per-object maps of FlutterWebRTCBase, so the per-input
// reset (ResetSingletonState) can empty what the channel offers no dispose call for.
class FuzzWebRTC : public flutter_webrtc_plugin::FlutterWebRTC {
 public:
  using FlutterWebRTC::FlutterWebRTC;
  std::vector<std::string> LivePeerConnections() {
    std::lock_guard<std::mutex> l(mutex_);
    std::vector<std::string> v;
    for (const auto& kv : peerconnections_) v.push_back(kv.first);
    return v;
  }
  std::vector<std::string> LiveStreams() {
    std::lock_guard<std::mutex> l(mutex_);
    std::vector<std::string> v;
    for (const auto& kv : local_streams_) v.push_back(kv.first);
    return v;
  }
  void ResetSingletonState() {
    {
      std::lock_guard<std::mutex> l(mutex_);
      peerconnections_.clear();
      local_streams_.clear();
      local_tracks_.clear();
      video_sources_.clear();
      video_capturers_.clear();
      renders_.clear();
      data_channel_observers_.clear();
      // peerConnectionClose erases the peerconnections_ entry that peerConnectionDispose needs, so
      // an input calling close() itself leaks its observer here (upstream bug); drop it.
      peerconnection_observers_.clear();
      key_providers_.clear();
    }
    // setLogSeverity / initialize{logSeverity} install a process-global log sink; the initial state
    // has none. Audio device selection (selectAudioInput/Output) goes back to index 0, which Init()
    // also selects before the first input.
    libwebrtc::LibWebRTCLogging::removeLogSink();
    SelectDefaultAudioDevices();
  }
  void SelectDefaultAudioDevices() {
    if (audio_device_.get()) {
      audio_device_->SetPlayoutDevice(0);
      audio_device_->SetRecordingDevice(0);
    }
  }
};

class Plugin : public flutter_webrtc_plugin::FlutterWebRTCPlugin {
 public:
  BinaryMessenger* messenger() override { return &messenger_; }
  TextureRegistrar* textures() override { return &textures_; }
  TaskRunner* task_runner() override { return &runner_; }
  FakeMessenger messenger_;
  FakeTextures textures_;
  InlineTaskRunner runner_;
};

// Ids handed out in replies during the current input.
struct Ids {
  std::mutex mu;
  std::vector<std::string> all;
  std::vector<std::string> pcs;
  std::vector<std::string> streams;
  // Every "...Id" value (string or integer, e.g. frameCryptorId, keyProviderId, dataCryptorId,
  // textureId) any reply of this input handed out, by key, for the per-input teardown.
  std::vector<std::pair<std::string, EncodableValue>> owned;
};

inline Plugin* g_plugin;
inline std::unique_ptr<FuzzWebRTC> g_webrtc;
inline std::unique_ptr<::MethodChannel> g_channel;
inline BinaryMessageHandler g_handler;

inline const flutter::StandardMethodCodec& Codec() { return flutter::StandardMethodCodec::GetInstance(); }

inline void CollectIds(const EncodableValue& v, Ids* ids) {
  if (const auto* m = std::get_if<EncodableMap>(&v)) {
    for (const auto& kv : *m) {
      const auto* k = std::get_if<std::string>(&kv.first);
      const auto* s = std::get_if<std::string>(&kv.second);
      const bool is_id = k && k->size() > 2 && k->compare(k->size() - 2, 2, "Id") == 0;
      if (is_id && (s || std::holds_alternative<int32_t>(kv.second) ||
                    std::holds_alternative<int64_t>(kv.second))) {
        std::lock_guard<std::mutex> l(ids->mu);
        ids->owned.emplace_back(*k, kv.second);
      }
      if (is_id && s) {
        std::lock_guard<std::mutex> l(ids->mu);
        ids->all.push_back(*s);
        if (*k == "peerConnectionId") ids->pcs.push_back(*s);
        if (*k == "streamId") ids->streams.push_back(*s);
      }
      CollectIds(kv.second, ids);
    }
  } else if (const auto* l = std::get_if<EncodableList>(&v)) {
    for (const auto& e : *l) CollectIds(e, ids);
  }
}

inline void Substitute(EncodableValue* v, Ids* ids) {
  if (auto* s = std::get_if<std::string>(v)) {
    if (s->size() == 2 && (*s)[0] == '$' && (*s)[1] >= '0' && (*s)[1] <= '9') {
      std::lock_guard<std::mutex> l(ids->mu);
      size_t i = (*s)[1] - '0';
      if (i < ids->all.size()) *s = ids->all[i];
    }
  } else if (auto* m = std::get_if<EncodableMap>(v)) {
    for (auto& kv : *m) Substitute(&kv.second, ids);
  } else if (auto* l = std::get_if<EncodableList>(v)) {
    for (auto& e : *l) Substitute(&e, ids);
  }
}

inline void Post(const std::vector<uint8_t>& msg, const std::shared_ptr<Ids>& ids) {
  g_handler(msg.data(), msg.size(), [ids](const uint8_t* reply, size_t reply_size) {
    if (!reply) return;
    flutter::MethodResultFunctions<EncodableValue> sink(
        [ids](const EncodableValue* r) {
          if (r) CollectIds(*r, ids.get());
        },
        nullptr, nullptr);
    Codec().DecodeAndProcessResponseEnvelope(reply, reply_size, &sink);
  });
}

inline void Call(const std::string& method, EncodableMap args, const std::shared_ptr<Ids>& ids) {
  flutter::MethodCall<EncodableValue> call(method, std::make_unique<EncodableValue>(std::move(args)));
  Post(*Codec().EncodeMethodCall(call), ids);
}

// libwebrtc's audio device module is PulseAudio on Linux and RTC_CHECK-aborts in
// PeerConnectionFactory::Initialize ("Failed to initialize the ADM") when no PulseAudio server is
// reachable; it connects without autospawn, and the libwebrtc wrapper offers no way to pass a dummy
// ADM. A desktop session always has a server, a fuzzing container does not, so start a private one
// with a null sink (no audio hardware involved), runtime dir a fresh directory under $TMPDIR.
//
// The server runs in the foreground as this process's direct child with PR_SET_PDEATHSIG=SIGKILL,
// so it dies together with the fuzzer. (A `--daemonize`d server outlives it by --exit-idle-time,
// and Mayhem's coverage collection traces every descendant: each seed then ran 20 s against the
// 10 s timeout and the run recorded 0 edges.) Readiness is the server's own sd_notify("READY=1")
// on a private datagram socket; a server that exits first closes the status pipe instead, and the
// harness aborts with a message rather than letting the ADM check fail later.
inline void StartPulseAudio() {
  if (getenv("PULSE_SERVER")) return;
  const char* tmp = getenv("TMPDIR");
  std::string dir = std::string(tmp && *tmp ? tmp : "/tmp") + "/fwpulse.XXXXXX";
  if (!mkdtemp(&dir[0])) {
    perror("fuzz harness: mkdtemp for the PulseAudio runtime dir");
    abort();
  }
  setenv("XDG_RUNTIME_DIR", dir.c_str(), 1);
  setenv("XDG_CONFIG_HOME", dir.c_str(), 1);
  setenv("HOME", dir.c_str(), 1);

  // Abstract-namespace notify socket: no path, nothing left behind. The name is the kernel's
  // autobind (bind with only sun_family), unique within the network namespace. Abstract names are
  // scoped per network namespace, not per PID namespace, so a getpid()-based name collided when
  // two Mayhem tasks (fuzz-sdp and fuzz-method-channel sanity checks) started at the same moment
  // in containers sharing a network namespace with equal PIDs, and the second bind() failed.
  int nfd = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0);
  sockaddr_un sa{};
  sa.sun_family = AF_UNIX;
  socklen_t salen = sizeof(sa_family_t);
  if (nfd < 0 || bind(nfd, reinterpret_cast<sockaddr*>(&sa), salen) != 0) {
    perror("fuzz harness: notify socket");
    abort();
  }
  salen = sizeof(sa);
  if (getsockname(nfd, reinterpret_cast<sockaddr*>(&sa), &salen) != 0 ||
      salen <= offsetof(sockaddr_un, sun_path) + 1 || sa.sun_path[0] != '\0') {
    perror("fuzz harness: notify socket name");
    abort();
  }
  const std::string name(sa.sun_path + 1, salen - offsetof(sockaddr_un, sun_path) - 1);

  // Everything the child needs is built before fork(): only async-signal-safe calls after it.
  std::vector<std::string> env_s;
  for (char** e = environ; *e; ++e) env_s.emplace_back(*e);
  env_s.push_back("NOTIFY_SOCKET=@" + name);
  std::vector<char*> envp;
  for (auto& e : env_s) envp.push_back(&e[0]);
  envp.push_back(nullptr);
  const char* argv[] = {"pulseaudio", "--daemonize=no", "--exit-idle-time=-1", "-n",
                        "--use-pid-file=no", "--disable-shm=yes", "--log-target=stderr",
                        "--log-level=error", "--load=module-null-sink",
                        "--load=module-native-protocol-unix", nullptr};
  const std::string log = dir + "/pulseaudio.log";
  const pid_t parent = getpid();
  pid_t pid = fork();
  if (pid < 0) abort();
  if (pid == 0) {
    prctl(PR_SET_PDEATHSIG, SIGKILL);
    if (getppid() != parent) _exit(127);
    // pulseaudio's own errors are not the target's output; they are shown if it fails to start.
    int logfd = open(log.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (logfd >= 0) {
      dup2(logfd, 1);
      dup2(logfd, 2);
    }
    execvpe("pulseaudio", const_cast<char**>(argv), envp.data());
    _exit(127);
  }
  // Wait for READY=1, checking every 100 ms whether the server died instead (pulseaudio closes
  // every inherited descriptor at startup, so a pipe cannot signal that). There is no deadline.
  pollfd fds[1] = {{nfd, POLLIN, 0}};
  bool ready = false;
  while (!ready) {
    int pr = poll(fds, 1, 100);
    if (pr < 0 && errno != EINTR) abort();
    if (pr > 0 && (fds[0].revents & POLLIN)) {
      char buf[256];
      ssize_t n = recv(nfd, buf, sizeof(buf) - 1, 0);
      if (n > 0) {
        buf[n] = 0;
        ready = strstr(buf, "READY=1") != nullptr;
      }
    } else if (int st; waitpid(pid, &st, WNOHANG) == pid) {
      fprintf(stderr, "fuzz harness: pulseaudio exited before it was ready; its log:\n");
      if (FILE* f = fopen(log.c_str(), "r")) {
        char line[512];
        while (fgets(line, sizeof line, f)) fputs(line, stderr);
        fclose(f);
      }
      abort();
    }
  }
  close(nfd);
  setenv("PULSE_SERVER", ("unix:" + dir + "/pulse/native").c_str(), 1);
}

inline void Init() {
  StartPulseAudio();
  g_plugin = new Plugin();
  g_webrtc = std::make_unique<FuzzWebRTC>(g_plugin);
  // Build the factory now with the default field trials, so an input's initialize{enableWARP,
  // zeroPlayoutDelay} is the same no-op for every input (the first call wins, process-wide).
  g_webrtc->EnsureWebRTCInitialized();
  g_webrtc->SelectDefaultAudioDevices();
  // Wire the channel exactly as linux/flutter_webrtc_plugin.cc does.
  g_channel = std::make_unique<::MethodChannel>(&g_plugin->messenger_, "FlutterWebRTC.Method",
                                                &flutter::StandardMethodCodec::GetInstance());
  g_channel->SetMethodCallHandler([](const MethodCall& call, std::unique_ptr<MethodResult> result) {
    auto proxy = MethodCallProxy::Create(call);
    g_webrtc->HandleMethodCall(*proxy, MethodResultProxy::Create(std::move(result), &g_plugin->runner_));
  });
  g_handler = g_plugin->messenger_.Get("FlutterWebRTC.Method");
  if (!g_handler) abort();
}

// Undoes everything the current input created or changed on the shared FlutterWebRTC instance.
inline void TearDown(const std::shared_ptr<Ids>& ids);

}  // namespace fw_fixture


inline void fw_fixture::TearDown(const std::shared_ptr<Ids>& ids) {
  std::vector<std::pair<std::string, EncodableValue>> owned;
  {
    std::lock_guard<std::mutex> l(ids->mu);
    owned = ids->owned;
  }
  // Objects with a dispose call of their own, by the id key their create reply used.
  static const std::pair<const char*, const char*> kDispose[] = {
      {"frameCryptorId", "frameCryptorDispose"},
      {"keyProviderId", "keyProviderDispose"},
      {"dataCryptorId", "dataPacketCryptorDispose"},
      {"textureId", "videoRendererDispose"},
  };
  for (const auto& o : owned)
    for (const auto& d : kDispose)
      if (o.first == d.first) Call(d.second, EncodableMap{{EncodableValue(d.first), o.second}}, ids);
  // Every stream and peer connection still registered, whoever created it (an input can also
  // create them with ids the harness never saw, e.g. through getUserMedia).
  for (const auto& s : g_webrtc->LiveStreams())
    Call("streamDispose", EncodableMap{{EncodableValue("streamId"), EncodableValue(s)}}, ids);
  for (const auto& pc : g_webrtc->LivePeerConnections()) {
    // Dispose first: it releases the observer but needs the map entry that Close then erases
    // (flutter_peerconnection.cc RTCPeerConnectionDispose/RTCPeerConnectionClose).
    Call("peerConnectionDispose", EncodableMap{{EncodableValue("peerConnectionId"), EncodableValue(pc)}}, ids);
    Call("peerConnectionClose", EncodableMap{{EncodableValue("peerConnectionId"), EncodableValue(pc)}}, ids);
  }
  g_webrtc->ResetSingletonState();
}
