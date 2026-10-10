#pragma once

#include <stdint.h>

namespace StudyBotRecording {

inline bool uploadCandidate(uint32_t bytes, bool directory, bool wav, bool active, bool skipped) {
  return bytes > 44 && !directory && wav && !active && !skipped;
}

template <typename FileType> void patchWavHeaderSizes(FileType &file, uint32_t dataBytes) {
  uint32_t position = file.position();
  uint32_t riffSize = 36 + dataBytes;
  file.seek(4);
  file.write(reinterpret_cast<const uint8_t *>(&riffSize), 4);
  file.seek(40);
  file.write(reinterpret_cast<const uint8_t *>(&dataBytes), 4);
  file.seek(position);
}

}
