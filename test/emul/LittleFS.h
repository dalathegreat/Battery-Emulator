#pragma once

#include <cstddef>
#include <cstdint>

// Enough of the file system for board_config.cpp to build. It holds no files.

class File {
 public:
  operator bool() const { return false; }
  bool isDirectory() const { return false; }
  size_t size() const { return 0; }
  size_t readBytes(char*, size_t) { return 0; }
  size_t write(const uint8_t*, size_t) { return 0; }
  void close() {}
};

class LittleFSFS {
 public:
  bool begin(bool, const char*, uint8_t, const char*) { return false; }
  bool format() { return false; }
  File open(const char*, const char*) { return File(); }
  bool exists(const char*) { return false; }
  bool remove(const char*) { return false; }
  bool rename(const char*, const char*) { return false; }
};

inline LittleFSFS LittleFS;
