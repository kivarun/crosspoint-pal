#pragma once

// Minimal native stand-in for the Arduino String class, copied from the
// FsHelpers host test stub, just enough for FsHelpers' `const String&`
// overloads to compile.
#include <string>

class String {
 public:
  String() = default;
  String(const char* s) : value_(s ? s : "") {}
  explicit String(const std::string& s) : value_(s) {}

  const char* c_str() const { return value_.c_str(); }
  size_t length() const { return value_.length(); }

 private:
  std::string value_;
};
