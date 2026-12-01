// Copyright (C) <2018> Intel Corporation
//
// SPDX-License-Identifier: Apache-2.0
#include "talk/owt/sdk/base/stringutils.h"

#include <optional>
#include <utility>

#include "rtc_base/base64.h"

namespace owt {
namespace base {
namespace {
// M151 removed rtc::Base64::IsBase64Char along with the rest of the class, and
// the free-function API in rtc_base/base64.h exposes no per-character check.
// The alphabet is fixed by RFC 4648, so check it here rather than changing what
// IsBase64EncodedString means.
//
// Deliberately NOT reimplemented as "Base64Decode(str).has_value()": that is
// stricter, because it also validates length and padding. Every caller uses
// this as a cheap guard *before* performing the real decode, so making the
// guard stricter than the decode would reject input the decode would accept.
bool IsBase64Char(char c) {
  return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
         (c >= '0' && c <= '9') || c == '+' || c == '/';
}
}  // namespace

bool StringUtils::IsBase64EncodedString(const std::string str) {
  for (size_t i = 0; i < str.size(); ++i) {
    if (!IsBase64Char(str.at(i)) && '=' != str.at(i)) {
      return false;
    }
  }
  return true;
}

bool StringUtils::Base64Decode(const std::string& in, std::string* out) {
  if (out == nullptr) {
    return false;
  }
  // kStrict matches the rtc::Base64::DO_STRICT that every OWT call site passed.
  std::optional<std::string> decoded =
      webrtc::Base64Decode(in, webrtc::Base64DecodeOptions::kStrict);
  if (!decoded.has_value()) {
    return false;
  }
  *out = std::move(*decoded);
  return true;
}
}  // namespace base
}  // namespace owt
