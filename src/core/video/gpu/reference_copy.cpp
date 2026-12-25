#include "core/video/gpu/reference_copy.h"

#include <Windows.h>
#include <d3d11.h>
#include <dxgi.h>
#include <wrl/client.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <format>
#include <span>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include "core/sync.h"
#include "core/thread_name.h"

namespace foc::video {
namespace {

// A picture's bytes without padding: the brightness rows, then the colour rows (half as many).
constexpr std::size_t picture_bytes(std::uint32_t width, std::uint32_t height, std::uint32_t sample_bytes) {
  return std::size_t{width} * sample_bytes * ((std::size_t{height} * 3) / 2);
}

}  // namespace

ReferenceCopy::ReferenceCopy(std::filesystem::path pictures, const std::filesystem::path& list,
                             std::uint32_t every)
    : every_(std::max<std::uint32_t>(every, 1)),
      pictures_path_(std::move(pictures)),
      pictures_(pictures_path_, std::ios::binary),  // (an ofstream's output: emptied first)
      list_(list) {
  list_ << "index,frame,width,height,format,offset\n";
  writer_ = std::thread([this] { write_loop(); });
}

ReferenceCopy::~ReferenceCopy() {
  {
    const MutexLock lock(mutex_);
    closing_ = true;
  }
  wake_.notify_all();
  try {
    writer_.join();
    list_ << std::format("# written {} ({} bytes), left out {}{}{}\n", written_, written_bytes_, left_out_,
                         stopped_.empty() ? "" : ", stopped: ", stopped_);
  } catch (...) {  // NOLINT(bugprone-empty-catch): a test aid's last line, not worth a crash
  }
}

bool ReferenceCopy::wanted() noexcept {
  return offered_++ % every_ == 0;
}

void ReferenceCopy::offer(ID3D11Texture2D& picture, std::uint64_t number) {
  take_copy();
  if (!wanted()) {
    return;
  }
  if (queued_) {
    ++left_out_;  // (the card is still at the last copy)
    return;
  }
  D3D11_TEXTURE2D_DESC description{};
  picture.GetDesc(&description);
  if (description.Format != DXGI_FORMAT_NV12 && description.Format != DXGI_FORMAT_P010) {
    ++left_out_;
    return;
  }
  if (staging_ == nullptr || staged_.Width != description.Width || staged_.Height != description.Height ||
      staged_.Format != description.Format) {
    staging_.Reset();
    picture.GetDevice(device_.ReleaseAndGetAddressOf());
    device_->GetImmediateContext(context_.ReleaseAndGetAddressOf());
    D3D11_TEXTURE2D_DESC staging = description;
    staging.MipLevels = 1;
    staging.ArraySize = 1;
    staging.Usage = D3D11_USAGE_STAGING;
    staging.BindFlags = 0;
    staging.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    staging.MiscFlags = 0;
    if (device_->CreateTexture2D(&staging, nullptr, staging_.GetAddressOf()) < 0) {
      staging_.Reset();
      ++left_out_;
      return;
    }
    staged_ = description;
  }
  context_->CopyResource(staging_.Get(), &picture);
  staged_number_ = number;
  queued_ = true;
}

void ReferenceCopy::offer(std::span<const std::byte> nv12, std::uint32_t width, std::uint32_t height,
                          std::uint64_t number) {
  if (!wanted()) {
    return;
  }
  {
    const MutexLock lock(mutex_);
    if (full_ || done_ || nv12.size() < picture_bytes(width, height, 1)) {
      left_out_ += done_ ? 0 : 1;
      return;
    }
    const std::span<const std::byte> whole = nv12.first(picture_bytes(width, height, 1));
    picture_.bytes.assign(whole.begin(), whole.end());
    picture_.number = number;
    picture_.width = width;
    picture_.height = height;
    picture_.sample_bytes = 1;
    full_ = true;
  }
  wake_.notify_one();
}

void ReferenceCopy::take_copy() {
  if (!queued_) {
    return;
  }
  D3D11_MAPPED_SUBRESOURCE mapped{};
  const HRESULT result =
      context_->Map(staging_.Get(), 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &mapped);
  if (result == DXGI_ERROR_WAS_STILL_DRAWING) {
    return;
  }
  queued_ = false;
  if (result < 0 || mapped.pData == nullptr) {
    ++left_out_;
    return;
  }
  const std::uint32_t sample_bytes = staged_.Format == DXGI_FORMAT_P010 ? 2 : 1;
  const std::size_t row = std::size_t{staged_.Width} * sample_bytes;
  const std::size_t rows = (std::size_t{staged_.Height} * 3) / 2;
  const std::size_t pitch = mapped.RowPitch;
  bool handed = false;
  {
    const MutexLock lock(mutex_);
    if (!full_ && !done_ && pitch >= row) {
      // (The colour rows follow the brightness rows at the same pitch, as Nv12Readback reads them.)
      picture_.bytes.resize(row * rows);
      const std::span<const std::byte> in(static_cast<const std::byte*>(mapped.pData), pitch * rows);
      const std::span<std::byte> to(picture_.bytes);
      for (std::size_t at = 0; at < rows; ++at) {
        std::memcpy(to.subspan(at * row, row).data(), in.subspan(at * pitch, row).data(), row);
      }
      picture_.number = staged_number_;
      picture_.width = staged_.Width;
      picture_.height = staged_.Height;
      picture_.sample_bytes = sample_bytes;
      full_ = true;
      handed = true;
    } else {
      left_out_ += done_ ? 0 : 1;
    }
  }
  context_->Unmap(staging_.Get(), 0);
  if (handed) {
    wake_.notify_one();
  }
}

void ReferenceCopy::write_loop() {
  name_this_thread(L"foo_out_chromecast: reference copy");
  SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
  Picture writing;  // (the other of the two pictures' rooms: swapped with picture_, never made again)
  for (;;) {
    {
      MutexLock lock(mutex_);
      while (!full_ && !closing_) {
        wake_.wait(lock);
      }
      if (!full_) {
        return;  // closing, nothing left to write
      }
      std::swap(writing, picture_);  // (the picture thread may fill the other meanwhile)
      full_ = false;
    }
    const bool written = write(writing);  // (outside the lock: a write may take some milliseconds)
    const MutexLock lock(mutex_);
    done_ = !written;
    if (done_) {
      return;
    }
  }
}

bool ReferenceCopy::write(const Picture& picture) {
  if (!stopped_.empty()) {
    return false;
  }
  if (written_bytes_ + picture.bytes.size() > kMostBytes) {
    stopped_ = "the most bytes";
    return false;
  }
  std::error_code error;
  const std::filesystem::space_info space = std::filesystem::space(pictures_path_.parent_path(), error);
  if (error || space.available < kLeastFree + picture.bytes.size()) {
    stopped_ = error ? "no free space figure" : "the drive's free space";
    return false;
  }
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): an ofstream writes chars
  pictures_.write(reinterpret_cast<const char*>(picture.bytes.data()),
                  static_cast<std::streamsize>(picture.bytes.size()));
  if (!pictures_) {
    stopped_ = "a failed write";
    return false;
  }
  list_ << std::format("{},{},{},{},{},{}\n", written_, picture.number, picture.width, picture.height,
                       picture.sample_bytes == 2 ? "p010" : "nv12", written_bytes_);
  written_bytes_ += picture.bytes.size();
  ++written_;
  return true;
}

}  // namespace foc::video
