// A test aid (unlisted: foo_out_chromecast.video.reference_every): every Nth picture given to the
// encoder, as it was given - NV12 or P010, the brightness rows then the colour rows, no padding -
// appended to one file, and each one's frame number to a list beside it, so that the sent stream
// can be scored after the cast against what it was made from (PSNR, SSIM, banding). A picture on
// a card is read back a picture or more late, never waited for; the file is written on a thread
// of its own, below normal priority. Bounded: it stops for good at kMostBytes written, or with
// less than kLeastFree left on the file's drive - and a picture that comes while the last is still
// being written is left out (counted).
#pragma once

#include <d3d11.h>
#include <wrl/client.h>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <span>
#include <string>
#include <thread>
#include <vector>

#include "core/sync.h"

namespace foc::video {

class ReferenceCopy {
 public:
  static constexpr std::uint64_t kMostBytes = std::uint64_t{1} << 30U;                 // 1 GiB of pictures
  static constexpr std::uint64_t kLeastFree = std::uint64_t{10} * 1000 * 1000 * 1000;  // 10 GB

  // Into `pictures` (raw, appended) and `list` (CSV), every `every`th picture offered.
  ReferenceCopy(std::filesystem::path pictures, const std::filesystem::path& list, std::uint32_t every);
  ~ReferenceCopy();
  ReferenceCopy(const ReferenceCopy&) = delete;
  ReferenceCopy& operator=(const ReferenceCopy&) = delete;
  ReferenceCopy(ReferenceCopy&&) = delete;
  ReferenceCopy& operator=(ReferenceCopy&&) = delete;

  // The picture given to the encoder as frame `number`: on its card (`picture`, NV12 or P010),
  // or in memory (`nv12`, 8 bits, `width` x `height`). Called on the thread that owns the card's
  // context; a copy queued earlier is taken first if the card has finished it.
  void offer(ID3D11Texture2D& picture, std::uint64_t number) FOC_EXCLUDES(mutex_);
  void offer(std::span<const std::byte> nv12, std::uint32_t width, std::uint32_t height, std::uint64_t number)
      FOC_EXCLUDES(mutex_);

 private:
  struct Picture {
    std::vector<std::byte> bytes;  // (its room kept: one picture's size, made once)
    std::uint64_t number = 0;
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::uint32_t sample_bytes = 1;  // 1: NV12, 2: P010
  };

  [[nodiscard]] bool wanted() noexcept;
  // The queued card copy into the writer's picture if the card has finished it and the writer is
  // free; the copy is let go either way unless the card is still at it.
  void take_copy() FOC_EXCLUDES(mutex_);
  void write_loop() FOC_EXCLUDES(mutex_);
  // The picture written, or why not: false once the bounds are met (and from then on).
  [[nodiscard]] bool write(const Picture& picture);

  std::uint32_t every_;
  std::uint64_t offered_ = 0;
  // The card's copy in flight (the picture thread's own).
  Microsoft::WRL::ComPtr<ID3D11Device> device_;
  Microsoft::WRL::ComPtr<ID3D11DeviceContext> context_;
  Microsoft::WRL::ComPtr<ID3D11Texture2D> staging_;
  D3D11_TEXTURE2D_DESC staged_{};
  std::uint64_t staged_number_ = 0;
  bool queued_ = false;
  std::uint64_t left_out_ = 0;

  // The writer's (its thread writes the file; the picture thread fills `picture_` while it is free,
  // the writer swapping it for the room of the picture it wrote last: two pictures' rooms in all).
  std::filesystem::path pictures_path_;
  std::ofstream pictures_;
  std::ofstream list_;
  std::uint64_t written_bytes_ = 0;
  std::uint64_t written_ = 0;
  std::string stopped_;  // why it stopped for good (empty: it has not)

  Mutex mutex_;
  CondVar wake_;
  Picture picture_ FOC_GUARDED_BY(mutex_);
  bool full_ FOC_GUARDED_BY(mutex_) = false;  // picture_ is waiting to be written
  bool done_ FOC_GUARDED_BY(mutex_) = false;  // stopped for good (bounds met)
  bool closing_ FOC_GUARDED_BY(mutex_) = false;
  std::thread writer_;
};

}  // namespace foc::video
