/*
 *  Copyright (c) 2013 The WebRTC project authors. All Rights Reserved.
 *
 *  Use of this source code is governed by a BSD-style license
 *  that can be found in the LICENSE file in the root of the source
 *  tree. An additional intellectual property rights grant can be found
 *  in the file PATENTS.  All contributing project authors may
 *  be found in the AUTHORS file in the root of the source tree.
 */
#ifndef OWT_BASE_CAMERACAPTURER_H_
#define OWT_BASE_CAMERACAPTURER_H_

#include <stddef.h>

#include <memory>

#include "api/video/video_frame.h"
#include "api/video/video_source_interface.h"
#include "media/base/video_adapter.h"
#include "media/base/video_broadcaster.h"

// This file is borrowed from webrtc project
namespace owt {
namespace base {

class CameraVideoCapturer : public webrtc::VideoSourceInterface<webrtc::VideoFrame> {
 public:
  CameraVideoCapturer();
  ~CameraVideoCapturer() override;

  void AddOrUpdateSink(webrtc::VideoSinkInterface<webrtc::VideoFrame>* sink,
                       const webrtc::VideoSinkWants& wants) override;
  void RemoveSink(webrtc::VideoSinkInterface<webrtc::VideoFrame>* sink) override;

 protected:
  void OnFrame(const webrtc::VideoFrame& frame);
  webrtc::VideoSinkWants GetSinkWants();

 private:
  void UpdateVideoAdapter();

  webrtc::VideoBroadcaster broadcaster_;
  webrtc::VideoAdapter video_adapter_;
};
}  // namespace base
}  // namespace owt

#endif  // OWT_BASE_CAMERACAPTURER_H_
