// Copyright (C) <2018> Intel Corporation
//
// SPDX-License-Identifier: Apache-2.0
#include <unordered_map>
#include <string>
#include "talk/owt/sdk/include/cpp/owt/base/logging.h"
#include "webrtc/rtc_base/log_sinks.h"
#include "webrtc/rtc_base/logging.h"
namespace owt {
namespace base {
#if !defined(NDEBUG)
LoggingSeverity Logging::min_severity_ = LoggingSeverity::kInfo;
#else
LoggingSeverity Logging::min_severity_ = LoggingSeverity::kNone;
#endif
// Due to a defect in C++ 11, static cast to int instead of enum value.
// http://www.open-std.org/jtc1/sc22/wg21/docs/lwg-defects.html#2148
static std::unordered_map<int, webrtc::LoggingSeverity> logging_severity_map = {
    {static_cast<int>(LoggingSeverity::kVerbose), webrtc::LS_VERBOSE},
    {static_cast<int>(LoggingSeverity::kInfo), webrtc::LS_INFO},
    {static_cast<int>(LoggingSeverity::kWarning), webrtc::LS_WARNING},
    {static_cast<int>(LoggingSeverity::kError), webrtc::LS_ERROR},
    {static_cast<int>(LoggingSeverity::kNone), webrtc::LS_NONE}};
static std::unordered_map<int, std::string> logging_param_map = {
    { static_cast<int>(LoggingSeverity::kVerbose), "verbose" },
    { static_cast<int>(LoggingSeverity::kInfo), "info" },
    { static_cast<int>(LoggingSeverity::kWarning), "warning" },
    { static_cast<int>(LoggingSeverity::kError), "error" },
    { static_cast<int>(LoggingSeverity::kNone), "none" } };
void Logging::Severity(LoggingSeverity severity) {
  min_severity_ = severity;
  webrtc::LogMessage::LogToDebug(logging_severity_map[static_cast<int>(severity)]);
}
void Logging::LogToConsole(LoggingSeverity severity) {
  min_severity_ = severity;
  webrtc::LogMessage::ConfigureLogging(logging_param_map[static_cast<int>(severity)].c_str());
}

void Logging::LogToFileRotate(LoggingSeverity severity, std::string& dir, size_t max_log_size) {
  min_severity_ = severity;
  static std::shared_ptr<webrtc::CallSessionFileRotatingLogSink> log_sink =
      std::make_shared<webrtc::CallSessionFileRotatingLogSink>(dir, max_log_size);
  log_sink->Init();
  webrtc::LogMessage::AddLogToStream(log_sink.get(), logging_severity_map[static_cast<int>(severity)]);
}

void Logging::LogToFileRotate(LoggingSeverity severity,
                              const std::string& dir,
                              const std::string& prefix,
                              size_t max_log_size) {
  min_severity_ = severity;
  static std::shared_ptr<webrtc::CallSessionFileRotatingLogSink> log_sink =
      // M151: the prefix parameter was an owt-deps-webrtc addition
      // ("Add support of rotating log to file with specified prefix", #202).
      // Upstream CallSessionFileRotatingLogSink only takes (dir, max_size),
      // so |prefix| is ignored -- log files use WebRTC's default naming.
      std::make_shared<webrtc::CallSessionFileRotatingLogSink>(dir,
                                                              max_log_size);
  log_sink->Init();
  webrtc::LogMessage::AddLogToStream(
      log_sink.get(), logging_severity_map[static_cast<int>(severity)]);
}

LoggingSeverity Logging::Severity() {
  return min_severity_;
}
}
}
