#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace esphome::esp32_remote_input {

// Return the declared Input payload size, excluding the separate Report ID.
// Unknown or malformed descriptors retain strict byte-for-byte matching.
inline size_t report_size(const std::vector<uint8_t> &descriptor, uint8_t report_id) {
  struct Globals { uint32_t size = 0, count = 0, id = 0; } globals, stack[8];
  size_t depth = 0, bits = 0;
  for (size_t offset = 0; offset < descriptor.size();) {
    const uint8_t prefix = descriptor[offset++];
    if (prefix == 0xfe) {
      if (descriptor.size() - offset < 2)
        return 0;
      const size_t length = descriptor[offset];
      offset += 2;
      if (descriptor.size() - offset < length)
        return 0;
      offset += length;
      continue;
    }
    const size_t length = (prefix & 3) == 3 ? 4 : (prefix & 3);
    if (descriptor.size() - offset < length)
      return 0;
    uint32_t value = 0;
    for (size_t index = 0; index < length; index++)
      value |= static_cast<uint32_t>(descriptor[offset++]) << (index * 8);
    switch (prefix & 0xfc) {
      case 0x74: globals.size = value; break;
      case 0x94: globals.count = value; break;
      case 0x84:
        if (value == 0 || value > 255)
          return 0;
        globals.id = value;
        break;
      case 0xa4:
        if (depth == 8)
          return 0;
        stack[depth++] = globals;
        break;
      case 0xb4:
        if (depth == 0)
          return 0;
        globals = stack[--depth];
        break;
      case 0x80:
        if (globals.id != report_id)
          break;
        if (globals.size == 0 || globals.count == 0 ||
            globals.size > 512 || globals.count > 512 ||
            globals.size * globals.count > 512 - bits)
          return 0;
        bits += globals.size * globals.count;
        break;
    }
  }
  return depth == 0 ? (bits + 7) / 8 : 0;
}

}  // namespace esphome::esp32_remote_input
