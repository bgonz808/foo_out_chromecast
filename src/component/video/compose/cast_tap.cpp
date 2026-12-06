#include "cast_tap.h"

#include <SDK/foobar2000.h>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>

#include "component/video/vis_host.h"

namespace foc {

namespace {
// A preview that has not asked for this long is gone (it asks several times a second).
constexpr std::chrono::seconds kWantedFor{2};
// Pictures come several times a second while a cast runs; none for this long: it ended.
constexpr std::chrono::milliseconds kLiveFor{500};
}  // namespace

CastTap& CastTap::instance() {
  static CastTap tap;
  return tap;
}

void CastTap::want(const Wanted& wanted) {
  const MutexLock lock(mutex_);
  wanted_ = wanted;
  wanted_at_ = Clock::now();
}

void CastTap::unwant() {
  const MutexLock lock(mutex_);
  wanted_.reset();
  pixels_ = {};  // (its memory with it: nobody looks now)
  width_ = 0;
  height_ = 0;
}

std::optional<CastTap::Wanted> CastTap::wanted(const GUID& visualizer) const {
  const MutexLock lock(mutex_);
  if (!wanted_ || wanted_->visualizer != visualizer || Clock::now() - wanted_at_ > kWantedFor) {
    return std::nullopt;
  }
  return wanted_;
}

void CastTap::put(std::span<const std::uint32_t> pixels, std::uint32_t width, std::uint32_t height,
                  double ahead_seconds) {
  constexpr std::chrono::seconds kSampledAfter{10};
  {
    const MutexLock lock(mutex_);
    if (!wanted_) {
      return;
    }
    pixels_.assign(pixels.begin(), pixels.end());
    width_ = width;
    height_ = height;
    ahead_ = ahead_seconds;
    ++number_;
    put_at_ = Clock::now();
    if (number_ == 1) {
      first_put_at_ = put_at_;
    }
    if (sampled_ || put_at_ - first_put_at_ < kSampledAfter) {
      return;
    }
    sampled_ = true;
  }
  // (Unlisted, for tests: one picture as the preview gets it, to look at.)
  if (fb2k::configStore::get()->getConfigInt("foo_out_chromecast.video.tap_file", 0) != 0) {
    write_sample(pixels, width, height);
  }
}

// A picture as a 32-bit BMP (top row first) in the temporary folder.
void CastTap::write_sample(std::span<const std::uint32_t> pixels, std::uint32_t width, std::uint32_t height) {
  std::wstring folder(MAX_PATH + 1, L'\0');
  folder.resize(GetTempPathW(static_cast<DWORD>(folder.size()), folder.data()));
  std::ofstream file(std::filesystem::path(folder) / L"foo_out_chromecast-tap.bmp", std::ios::binary);
  BITMAPINFOHEADER info{};
  info.biSize = sizeof(info);
  info.biWidth = static_cast<LONG>(width);
  info.biHeight = -static_cast<LONG>(height);  // top row first
  info.biPlanes = 1;
  info.biBitCount = 32;  // NOLINT(readability-magic-numbers): bits a pixel
  info.biCompression = BI_RGB;
  const auto bytes = static_cast<DWORD>(pixels.size_bytes());
  BITMAPFILEHEADER header{};
  header.bfType = 0x4D42;  // NOLINT(readability-magic-numbers): "BM"
  header.bfOffBits = sizeof(header) + sizeof(info);
  header.bfSize = header.bfOffBits + bytes;
  // NOLINTBEGIN(cppcoreguidelines-pro-type-reinterpret-cast): bytes out
  file.write(reinterpret_cast<const char*>(&header), sizeof(header));
  file.write(reinterpret_cast<const char*>(&info), sizeof(info));
  file.write(reinterpret_cast<const char*>(pixels.data()), static_cast<std::streamsize>(bytes));
  // NOLINTEND(cppcoreguidelines-pro-type-reinterpret-cast)
}

bool CastTap::latest(std::uint64_t after, HostedFrame& out, double& ahead_seconds) const {
  const MutexLock lock(mutex_);
  if (number_ <= after || pixels_.empty() || Clock::now() - put_at_ > kLiveFor) {
    return false;
  }
  out.pixels.assign(pixels_.begin(), pixels_.end());
  out.width = static_cast<int>(width_);
  out.height = static_cast<int>(height_);
  out.number = number_;
  out.shared.reset();
  ahead_seconds = ahead_;
  return true;
}

bool CastTap::live() const {
  const MutexLock lock(mutex_);
  return number_ != 0 && !pixels_.empty() && Clock::now() - put_at_ <= kLiveFor;
}

}  // namespace foc
