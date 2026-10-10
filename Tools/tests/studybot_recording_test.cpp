#include "../../studybot_code/StudyBotRecording.h"
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <vector>

struct MemoryFile {
  std::vector<uint8_t> bytes;
  uint32_t cursor = 0;
  uint32_t position() const { return cursor; }
  void seek(uint32_t offset) { cursor = offset; }
  size_t write(const uint8_t *data, size_t count) {
    if (bytes.size() < cursor + count)
      bytes.resize(cursor + count);
    memcpy(bytes.data() + cursor, data, count);
    cursor += count;
    return count;
  }
};

int main() {
  struct Entry {
    uint32_t size;
    bool directory, wav, active, skipped;
  };
  const Entry files[] = {
      {0, false, true, false, false},      {44, false, true, false, false},
      {90000, true, true, false, false},   {90000, false, true, true, false},
      {90000, false, true, false, true},   {90000, false, false, false, false},
      {986924, false, true, false, false},
  };
  for (int scan = 0; scan < 3; ++scan) {
    int selected = -1;
    for (int i = 0; i < 7; ++i) {
      const auto &f = files[i];
      if (StudyBotRecording::uploadCandidate(f.size, f.directory, f.wav, f.active, f.skipped)) {
        selected = i;
        break;
      }
    }
    assert(selected == 6);
  }
  MemoryFile file;
  std::vector<uint8_t> audio(128, 0x5A);
  file.seek(44);
  file.write(audio.data(), audio.size());
  StudyBotRecording::patchWavHeaderSizes(file, audio.size());
  assert(file.position() == 172);
  uint32_t riffSize, dataSize;
  memcpy(&riffSize, file.bytes.data() + 4, 4);
  memcpy(&dataSize, file.bytes.data() + 40, 4);
  assert(riffSize == 164 && dataSize == 128);
  assert(memcmp(file.bytes.data() + 44, audio.data(), audio.size()) == 0);
  uint8_t nextSample[] = {0x10, 0x20};
  file.write(nextSample, 2);
  StudyBotRecording::patchWavHeaderSizes(file, 130);
  assert(file.position() == 174);
  assert(file.bytes[172] == 0x10 && file.bytes[173] == 0x20);
  memcpy(&dataSize, file.bytes.data() + 40, 4);
  assert(dataSize == 130);
  puts("Empty-file queue progression and safe WAV checkpoint tests passed.");
}
