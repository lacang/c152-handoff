#pragma once

#include <cstddef>
#include <cstdint>

// Shared I2S0/ES8311 full-duplex audio path for the M5Stack StopWatch.
// The network and UI remain outside the audio task; it exchanges bounded
// PCM frames with C152BridgeClient and applies ESP-SR FD AEC locally.
class C152DuplexAudio {
 public:
  bool begin();
  bool ready() const;
  void setMicrophoneEnabled(bool enabled);
  bool microphoneEnabled() const;
  void setVolumeStep(uint8_t step);
  bool playbackActive() const;
  bool startDiagnosticMicProbe(uint16_t duration_ms);
  bool diagnosticMicProbeDone() const;
  void diagnosticMicProbeResult(uint32_t& samples, uint32_t& rms, uint32_t& peak) const;
  bool startDiagnosticTone(uint16_t duration_ms);
  bool diagnosticToneDone() const;
  uint32_t diagnosticToneSamples() const;
  void submitAmbient(const int16_t* pcm, size_t samples);
  void clearAmbient();
  // UI-only level meters (0..255): AEC-cleaned mic and played-back TTS.
  uint8_t micLevel() const;
  uint8_t playbackLevel() const;

 private:
  static void taskEntry(void* argument);
  void audioTask();
};

extern C152DuplexAudio DuplexAudio;
