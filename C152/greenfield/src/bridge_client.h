#pragma once

#include <Arduino.h>
#include <cstddef>
#include <cstdint>

// Device-side C152 Bridge transport. The WebSocket is established in the
// foreground loop; microphone callbacks only copy PCM into a bounded queue.
class C152BridgeClient {
 public:
  void begin();
  void loop();
  bool ready() const;
  bool modeChangePending() const;
  bool turnActive() const;
  bool ttsActive() const;
  bool ttsPending() const;
  size_t ttsBacklogFrames() const;
  bool errorNoticeActive() const;
  bool startTurn(const char* brain = "companion", const char* input_mode = "ptt");
  bool startListening(const char* brain = "companion");
  void stopListening();
  bool continuousListening() const;
  bool continuousListeningReady() const;
  void setMode(const char* mode);
  void cycleChatModel();
  // Same mode.set message as cycleChatModel(), but to a named model.
  bool selectChatModel(const char* model);
  void openUsbSetup();
  void clearChatHistory();
  const char* chatModelText() const;
  void pushPcm(const int16_t* samples, size_t count);
  void endTurn(uint32_t hold_ms, uint32_t record_requests,
               uint32_t callback_blocks, uint32_t captured_samples,
               uint32_t callback_span_ms);
  void interruptTurn(const char* reason = "unspecified");
  void reportPlayback(const char* status);
  bool takeTtsFrame(int16_t* destination, size_t capacity_samples);
  const char* statusText() const;
  const char* textLine() const;
  const char* modeText() const;
  // Public only so the transport callback can forward socket events.
  void onEvent(uint8_t type, uint8_t* payload, size_t length);

 private:
  bool sendControl(const char* type, uint32_t hold_ms = 0,
                   uint32_t record_requests = 0, uint32_t callback_blocks = 0,
                   uint32_t captured_samples = 0, uint32_t callback_span_ms = 0,
                   const char* reason = nullptr);
  void processControl(const uint8_t* payload, size_t length);
};

extern C152BridgeClient Bridge;
