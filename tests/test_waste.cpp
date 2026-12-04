#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "core/diagnostics/stream_log.h"
#include "core/diagnostics/waste.h"
#include "testing.h"

namespace {

bool near(double value, double expected) {
  return std::abs(value - expected) < 1e-9;
}

// The picture thrown away at a drop is what was made from the device's position on: for
// the playing stream from where it is, for one waiting behind it all of it.
FOC_TEST(waste_counts_the_picture_not_played) {
  using foc::waste::picture_unplayed_seconds;
  constexpr std::uint32_t kRate = 44100;
  // 30 s made (1800 frames at 60), the device at 10 s: 20 s thrown away.
  FOC_CHECK(near(picture_unplayed_seconds(1800, std::uint64_t{10} * kRate, kRate, 60), 20.0));
  // Not started (or waiting behind): all of it.
  FOC_CHECK(near(picture_unplayed_seconds(1800, 0, kRate, 60), 30.0));
  // The device past what was made (the picture behind): nothing.
  FOC_CHECK(near(picture_unplayed_seconds(600, std::uint64_t{20} * kRate, kRate, 60), 0.0));
  // Part of a frame played: that frame is not counted as thrown away.
  FOC_CHECK(near(picture_unplayed_seconds(61, (kRate / 60) + 1, kRate, 60), 59.0 / 60.0));
  FOC_CHECK(near(picture_unplayed_seconds(48, kRate, kRate, 24), 1.0));  // at 24 frames a second
}

// The log: a line at each drop and each minute, appended; past its size the file starts
// again and the one before is kept as .old.
FOC_TEST(stream_log_appends_and_starts_again_past_its_size) {
  const std::filesystem::path folder = std::filesystem::temp_directory_path() / "foc_test_stream_log";
  std::filesystem::remove_all(folder);
  std::filesystem::create_directories(folder);
  const std::filesystem::path file = folder / "streams.csv";
  foc::StreamLog log(file, 400);
  log.drop(19.5, 18.25, 20000, 17800);
  const std::vector<std::int32_t> delays{12, -1, 340};
  log.minute(20000, 18000, 900, delays);
  std::ifstream in(file);
  const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  in.close();
  FOC_CHECK(text.find(",drop,19.50,18.25,20000,17800\n") != std::string::npos);
  FOC_CHECK(text.find(",minute,20000,18000,900,12,-1,340\n") != std::string::npos);
  for (int index = 0; index < 10; ++index) {
    log.drop(1.0, 1.0, 5000, 4000);
  }
  std::filesystem::path old = file;
  old += ".old";
  FOC_CHECK(std::filesystem::exists(old));
  std::ifstream after(file, std::ios::ate);
  FOC_CHECK(after && after.tellg() <= 400);
  after.close();
  std::filesystem::remove_all(folder);
}

}  // namespace
