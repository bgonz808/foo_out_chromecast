#include "cover_worker.h"

#include <SDK/foobar2000.h>

#include <wincodec.h>
#include <wrl/client.h>

#include <cstdint>
#include <exception>
#include <memory>
#include <utility>

#include "component/cover_art.h"
#include "component/video/layout/cover_store.h"
#include "core/sync.h"
#include "core/thread_name.h"
#include "core/video/layout/release_runs.h"

namespace foc::layout {

CoverWorker::CoverWorker(std::shared_ptr<CoverDrop> drop) : drop_(std::move(drop)) {
  thread_ = std::thread([this] { run(); });
}

CoverWorker::~CoverWorker() {
  {
    const MutexLock lock(mutex_);
    quitting_ = true;
  }
  abort_.set();
  asked_.notify_all();
  if (thread_.joinable()) {
    thread_.join();
  }
}

void CoverWorker::ask(const metadb_handle_ptr& track, std::uint64_t generation) {
  {
    const MutexLock lock(mutex_);
    track_ = track;
    generation_ = generation;
    pending_ = true;
  }
  asked_.notify_one();
}

void CoverWorker::run() {
  name_this_thread(L"foo_out_chromecast: covers");
  SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
  const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
  {
    Microsoft::WRL::ComPtr<IWICImagingFactory> imaging;
    void* created = nullptr;
    if (CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_IWICImagingFactory,
                         &created) >= 0 &&
        created != nullptr) {
      imaging.Attach(static_cast<IWICImagingFactory*>(created));
    }
    std::shared_ptr<const CoverBytes> shown;  // the cover the layout has
    for (;;) {
      metadb_handle_ptr track;
      std::uint64_t generation = 0;
      {
        MutexLock lock(mutex_);
        while (!pending_ && !quitting_) {
          asked_.wait(lock);
        }
        if (quitting_) {
          break;
        }
        track = std::move(track_);
        generation = generation_;
        pending_ = false;
      }
      shown = make(track, generation, imaging.Get(), std::move(shown));
    }
  }
  if (com >= 0) {
    CoUninitialize();
  }
}

std::shared_ptr<const CoverBytes> CoverWorker::make(const metadb_handle_ptr& track, std::uint64_t generation,
                                                    IWICImagingFactory* imaging,
                                                    std::shared_ptr<const CoverBytes> shown) {
  std::shared_ptr<const CoverBytes> bytes;
  try {
    if (track.is_valid()) {
      bytes = track_cover(track, abort_);
    }
  } catch (const std::exception&) {
    bytes = nullptr;  // no cover, or it cannot be read: the layout shows none
  }
  const bool same = bytes != nullptr && bytes == shown;
  bool ground = false;
  {
    const MutexLock lock(drop_->mutex);
    ground = drop_->ground;
  }
  CoverPixels found;
  if (!same && bytes != nullptr && imaging != nullptr) {
    // Decoded lately, for this picture or another (cover_store.h): as it was, copied for the drop.
    const std::uint64_t key = video::layout::release_hash(bytes->bytes());
    if (const std::shared_ptr<const CoverPixels> kept =
            CoverStore::instance().pixels(key, kCoverSide, ground)) {
      found = *kept;
    } else {
      decode_cover(*imaging, bytes->bytes(), found, kCoverSide, ground);
      CoverStore::instance().keep_pixels(key, kCoverSide, ground, std::make_shared<const CoverPixels>(found));
    }
  }
  const MutexLock lock(drop_->mutex);
  if (drop_->generation != generation) {
    return shown;  // a newer one was asked for meanwhile: this one is not shown
  }
  drop_->same = same;
  drop_->cover = std::move(found);
  drop_->ready = true;
  return bytes;
}

}  // namespace foc::layout
