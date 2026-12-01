// Copyright (C) <2018> Intel Corporation
//
// SPDX-License-Identifier: Apache-2.0
#ifndef OWT_BASE_STRINGUTILS_H_
#define OWT_BASE_STRINGUTILS_H_
#include <string>
namespace owt {
namespace base {
/// This class provides utilities for string processing.
class StringUtils {
 public:
  /// Check if all characters are base 64 allowed or '='.
  static bool IsBase64EncodedString(const std::string str);

  /// Strict base64 decode. Returns false and leaves |out| untouched on
  /// malformed input.
  ///
  /// M151 replaced rtc::Base64 (a class of static methods) with free functions
  /// in rtc_base/base64.h, and Base64Decode there returns
  /// std::optional<std::string> instead of taking a bool/out-param. This
  /// wrapper keeps the old shape so the seven call sites -- all of which are
  /// `if (!Decode(...)) { ...error... }` -- stay one-line changes instead of
  /// each needing to be restructured around an optional.
  static bool Base64Decode(const std::string& in, std::string* out);
};
}
}
#endif  // OWT_BASE_STRINGUTILS_H_
