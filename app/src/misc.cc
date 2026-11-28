// Starboard APIs the TouchPad has no backing for: accessibility settings,
// speech synthesis, microphone, thread sampling (profiler), UI navigation.
// Each answers "unavailable" in the form Cobalt expects.
#include <string.h>

#include "platform.h"
#include "starboard/accessibility.h"
#include "starboard/microphone.h"
#include "starboard/speech_synthesis.h"
#include "starboard/thread.h"
#include "starboard/ui_navigation.h"

extern "C" {

bool SbAccessibilityGetTextToSpeechSettings(SbAccessibilityTextToSpeechSettings* out) {
  if (!out) return false;
  memset(out, 0, sizeof *out);
  return true;
}
bool SbAccessibilityGetDisplaySettings(SbAccessibilityDisplaySettings* out) {
  if (!out) return false;
  memset(out, 0, sizeof *out);
  return true;
}
bool SbAccessibilityGetCaptionSettings(SbAccessibilityCaptionSettings* out) {
  if (!out) return false;
  memset(out, 0, sizeof *out);  // every setting "unsupported"
  return true;
}
bool SbAccessibilitySetCaptionsEnabled(bool) { return false; }

bool SbSpeechSynthesisIsSupported() { return false; }
void SbSpeechSynthesisSpeak(const char*) {}
void SbSpeechSynthesisCancel() {}

int SbMicrophoneGetAvailable(SbMicrophoneInfo*, int) { return 0; }
bool SbMicrophoneIsSampleRateSupported(SbMicrophoneId, int) { return false; }
SbMicrophone SbMicrophoneCreate(SbMicrophoneId, int, int) { return kSbMicrophoneInvalid; }
void SbMicrophoneDestroy(SbMicrophone) {}
bool SbMicrophoneOpen(SbMicrophone) { return false; }
int SbMicrophoneRead(SbMicrophone, void*, int) { return -1; }
bool SbMicrophoneClose(SbMicrophone) { return false; }

SbThreadSampler SbThreadSamplerCreate(SbThread) { return kSbThreadSamplerInvalid; }
void SbThreadSamplerDestroy(SbThreadSampler) {}
SbThreadContext SbThreadSamplerFreeze(SbThreadSampler) { return kSbThreadContextInvalid; }
bool SbThreadSamplerThaw(SbThreadSampler) { return false; }
bool SbThreadContextGetPointer(SbThreadContext, SbThreadContextProperty, void**) { return false; }

bool SbUiNavGetInterface(SbUiNavInterface*) { return false; }

}  // extern "C"
