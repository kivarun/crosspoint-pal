#pragma once

#include <Print.h>

#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

// Host stub of HalStorage for the sleep-slideshow frame tests: FILE-backed
// HalFile plus std::filesystem directory enumeration. Only the surface the
// slideshow frame chain uses (openFileForRead, open, size/read/seek/close,
// isDirectory/openNextFile/getName) is implemented.

constexpr int O_RDONLY = 1;

class HalFile : public Print {
 public:
  HalFile() = default;
  explicit HalFile(const std::filesystem::path& path);
  HalFile(HalFile&&) = default;
  HalFile& operator=(HalFile&&) = default;
  ~HalFile() override { close(); }
  HalFile(const HalFile&) = delete;
  HalFile& operator=(const HalFile&) = delete;

  bool open(const std::filesystem::path& path, bool write = false);
  bool close();
  explicit operator bool() const { return file_ || directory_; }
  bool isOpen() const { return file_ != nullptr; }

  // FILE surface
  int read() { return file_ ? std::fgetc(file_.get()) : -1; }
  size_t read(void* buffer, size_t length);
  int readBytes(void* buffer, size_t length) { return static_cast<int>(read(buffer, length)); }
  bool seek(uint32_t position);
  bool seekCur(int32_t delta) { return positionValid() ? seek(static_cast<uint32_t>(position() + delta)) : false; }
  int32_t size() const { return file_ ? static_cast<int32_t>(std::filesystem::file_size(path_)) : 0; }
  int32_t position() { return file_ ? static_cast<int32_t>(std::ftell(file_.get())) : 0; }
  bool positionValid() const { return file_ != nullptr; }
  size_t write(uint8_t) override { return 0; }
  size_t write(const void*, size_t) { return 0; }

  // Directory surface
  bool isDirectory() const { return directory_; }
  HalFile openNextFile();
  void getName(char* buffer, size_t size);

 private:
  std::string name_;
  std::filesystem::path path_;
  std::unique_ptr<std::FILE, int (*)(std::FILE*)> file_{nullptr, &std::fclose};
  bool directory_ = false;
  std::vector<std::filesystem::directory_entry> entries_;
  size_t entryIndex_ = 0;
};

class HalStorage {
 public:
  bool ready() const { return true; }
  bool openFileForRead(const char* /*module*/, const std::string& path, HalFile& file);
  bool openFileForWrite(const char* /*module*/, const std::string& path, HalFile& file);
  bool remove(const char* path);
  HalFile open(const char* path, int oflag = O_RDONLY);
  // Host stub of the device's overwrite-write helper. When sandboxRoot is
  // set, the device-only /.crosspoint/ diagnostics paths are redirected into
  // it (they are SD-rooted on the device and unwritable on the host); other
  // absolute paths pass through unchanged. When failWrites is set, every
  // write fails (SD-failure injection).
  bool writeFile(const char* path, const char* content);
  bool exists(const char* path);
  // Device semantics mirrored: missing / directory / empty / above-cap /
  // short-read files fail (false), so an unreadable report is never treated
  // as verified.
  bool readFileToString(const char* /*module*/, const std::string& path, size_t cap, std::string& out);
  static HalStorage& getInstance() { return instance; }

  static std::filesystem::path sandboxRoot;
  static bool failWrites;

 private:
  static HalStorage instance;
};

#define Storage HalStorage::getInstance()
