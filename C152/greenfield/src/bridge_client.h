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
  bool turnActive() const;
  bool startTurn(const char* mode = "auto");
  void setMode(const char* mode);
  void pushPcm(const int16_t* samples, size_t count);
  void endTurn();
  void interruptTurn();
  bool takeTtsFrame(int16_t* destination, size_t capacity_samples);
  const char* statusText() const;
  const char* textLine() const;
  const char* modeText() const;
  // Public only so the transport callback can forward socket events.
  void onEvent(uint8_t type, uint8_t* payload, size_t length);

 private:
  void sendControl(const char* type);
  void processControl(const uint8_t* payload, size_t length);
};

extern C152BridgeClient Bridge;
