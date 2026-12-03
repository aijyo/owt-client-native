// Copyright (C) <2018> Intel Corporation
//
// SPDX-License-Identifier: Apache-2.0
#ifndef OWT_NATIVE_HANDLE_BUFFER_H_
#define OWT_NATIVE_HANDLE_BUFFER_H_
#include <functional>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <utility>
#include "absl/base/no_destructor.h"
#include "api/video/video_frame_buffer.h"

namespace owt {
namespace base {
using namespace webrtc;
class NativeHandleBuffer : public webrtc::VideoFrameBuffer {
 public:
  enum class Layout { kOpaque, kD3D11VA, kD3D11Image, kVaSurface };
  using Mapping =
      std::function<webrtc::scoped_refptr<webrtc::I420BufferInterface>()>;
  NativeHandleBuffer(void* handle,
                     int width,
                     int height,
                     Layout layout = Layout::kOpaque)
      : handle_(handle), width_(width), height_(height), layout_(layout) {
    RegisterLayout();
  }
  NativeHandleBuffer(std::shared_ptr<void> owner,
                     int width,
                     int height,
                     Layout layout,
                     Mapping mapping = {})
      : handle_(owner.get()),
        width_(width),
        height_(height),
        layout_(layout),
        owner_(std::move(owner)),
        mapping_(std::move(mapping)) {
    RegisterLayout();
  }
  // A D3D11VA snapshot and its conversion retain the exact decoded frame.
  NativeHandleBuffer(std::shared_ptr<void> d3d11va,
                     int width,
                     int height,
                     Mapping mapping)
      : NativeHandleBuffer(std::move(d3d11va),
                           width,
                           height,
                           Layout::kD3D11VA,
                           std::move(mapping)) {}
  ~NativeHandleBuffer() override {
    if (layout_ != Layout::kOpaque) {
      auto& registry = Registry();
      std::lock_guard<std::mutex> lock(registry.mutex);
      registry.frames.erase(this);
    }
  }
  Type type() const override { return Type::kNative; }
  int width() const override { return width_; }
  int height() const override { return height_; }
  webrtc::scoped_refptr<webrtc::I420BufferInterface> ToI420() override {
    return mapping_ ? mapping_() : nullptr;
  }
  void* native_handle() const { return handle_; }
  // Native application frames and different platform handles share the same
  // WebRTC kNative type. Downcast only after verifying the registered layout.
  static void* Find(const webrtc::VideoFrameBuffer* frame, Layout layout) {
    auto& registry = Registry();
    std::lock_guard<std::mutex> lock(registry.mutex);
    auto it = registry.frames.find(frame);
    if (it == registry.frames.end() || it->second->layout_ != layout)
      return nullptr;
    return it->second->handle_;
  }

 private:
  struct Handles {
    std::mutex mutex;
    std::unordered_map<const webrtc::VideoFrameBuffer*, NativeHandleBuffer*>
        frames;
  };
  static Handles& Registry() {
    static absl::NoDestructor<Handles> handles;
    return *handles;
  }
  void RegisterLayout() {
    if (layout_ == Layout::kOpaque)
      return;
    auto& registry = Registry();
    std::lock_guard<std::mutex> lock(registry.mutex);
    registry.frames.emplace(this, this);
  }
  void* handle_;
  const int width_;
  const int height_;
  const Layout layout_;
  std::shared_ptr<void> owner_;
  Mapping mapping_;
};
}  // namespace base
}  // namespace owt
#endif  // OWT_NATIVE_HANDLE_BUFFER_H_
