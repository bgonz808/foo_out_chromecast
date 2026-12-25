// Loopback integration test: a real TCP client fetches a stream from the server,
// the way a Cast device would.
#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <fstream>
#include <initializer_list>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "core/memory/byte_ring.h"
#include "core/net.h"
#include "core/pcm_stream.h"
#include "core/stream_server.h"
#include "core/video/encode/video_encoder.h"
#include "core/video/stream/video_frames.h"
#include "testing.h"

namespace {

using namespace std::chrono_literals;
using foc::PcmFormat;
using foc::PcmStream;
using foc::StreamServer;

// The servers here listen on 127.0.0.1 only: a test program never asks Windows Firewall for anything.
constexpr StreamServer::Reach kThisPc = StreamServer::Reach::ThisPc;
constexpr PcmFormat kFormat{.sample_rate = 8000, .channels = 1, .bits_per_sample = 16};
constexpr DWORD kReceiveTimeoutMs = 5000;

// Sends one request to the server and returns everything it answers until it closes.
std::string fetch(std::uint16_t port, std::string_view request) {
  const std::vector<foc::SocketAddress> addresses = foc::resolve_host("127.0.0.1", port);
  if (addresses.empty()) {
    return {};
  }
  const foc::Socket client(socket(AF_INET, SOCK_STREAM, IPPROTO_TCP));
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): setsockopt's untyped option value
  setsockopt(client.get(), SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&kReceiveTimeoutMs),
             sizeof(kReceiveTimeoutMs));
  if (connect(client.get(), addresses.front().data(), addresses.front().length()) != 0) {
    return {};
  }
  send(client.get(), request.data(), static_cast<int>(request.size()), 0);
  std::string response;
  std::array<char, 4096> chunk{};
  while (true) {
    const int received = recv(client.get(), chunk.data(), static_cast<int>(chunk.size()), 0);
    if (received <= 0) {
      break;
    }
    response.append(chunk.data(), static_cast<std::size_t>(received));
  }
  return response;
}

// A skip, as the fragment buffers see it: the device opens the next stream before it
// closes the last. Two buffers are kept, so both connections get one grown already - with
// one kept, the second grew its own from nothing every skip. Given back with both kept,
// the smallest goes.
FOC_TEST(stream_server_keeps_a_fragment_buffer_for_each_of_a_skips_connections) {
  StreamServer server(0, kThisPc);
  const auto with_room = [](std::size_t room) {
    std::vector<std::byte> buffer;
    buffer.reserve(room);
    return buffer;
  };
  server.keep_spare(with_room(4000000));
  server.keep_spare(with_room(3000000));
  for (int skip = 0; skip < 3; ++skip) {
    std::vector<std::byte> last = server.take_spare();
    std::vector<std::byte> next = server.take_spare();
    FOC_CHECK(last.capacity() == 4000000 && next.capacity() == 3000000);
    server.keep_spare(std::move(next));
    server.keep_spare(std::move(last));
  }
  server.keep_spare(with_room(1000));  // smaller than both kept: it goes
  FOC_CHECK(server.take_spare().capacity() == 4000000 && server.take_spare().capacity() == 3000000);
}

FOC_TEST(stream_server_serves_a_published_stream) {
  StreamServer server(0, kThisPc);
  FOC_CHECK(server.ok());
  FOC_CHECK(server.port() != 0);

  const auto stream =
      std::make_shared<PcmStream>(kFormat, PcmStream::Options{.capacity_frames = 1024, .lead_frames = 0});
  const std::vector<float> samples(100, 0.5F);
  FOC_CHECK(stream->write(samples) == 100);
  stream->finish();

  const std::string path = server.publish(stream);
  FOC_CHECK(path.starts_with("/stream/") && path.ends_with(".wav"));
  FOC_CHECK(path.size() == std::string_view("/stream/.wav").size() + 32);  // 128-bit token

  const std::string response = fetch(server.port(), "GET " + path + " HTTP/1.1\r\nHost: test\r\n\r\n");
  FOC_CHECK(response.starts_with("HTTP/1.1 200 OK\r\n"));
  FOC_CHECK(response.find("Content-Type: audio/wav\r\n") != std::string::npos);
  FOC_CHECK(response.find("Connection: close\r\n") != std::string::npos);
  FOC_CHECK(response.find("Cache-Control: no-cache, no-store\r\n") != std::string::npos);  // live audio
  const std::size_t body_start = response.find("\r\n\r\n");
  FOC_CHECK(body_start != std::string::npos);
  if (body_start != std::string::npos) {
    const std::string_view body = std::string_view(response).substr(body_start + 4);
    FOC_CHECK(body.size() == 44 + 200);  // WAV header + 100 mono 16-bit frames
    FOC_CHECK(body.starts_with("RIFF"));
    FOC_CHECK(body.size() == 244 && body[44] == '\x00' && body[45] == '\x40');  // 0.5 -> 0x4000
  }
  FOC_CHECK(stream->frames_read() == 100);
}

// A FLAC stream, fetched the way a device would. The audio is a fixed sequence of
// whole-numbered samples, so an outside check can regenerate it: when
// FOC_FLAC_DUMP names a file, the fetched stream is written there for the reference
// decoder (see tools/flac_verify.py and the project notes).
FOC_TEST(stream_server_serves_flac) {
  constexpr PcmFormat kStereo{.sample_rate = 44100, .channels = 2, .bits_per_sample = 16};
  constexpr std::size_t kFrames = 10000;  // two full blocks and a partial one
  constexpr std::uint32_t kMultiplier = 1103515245;
  constexpr std::uint32_t kIncrement = 12345;
  constexpr float kFullScale = 32768.0F;
  StreamServer server(0, kThisPc);
  FOC_CHECK(server.ok());
  const auto stream = std::make_shared<PcmStream>(kStereo, PcmStream::Options{.capacity_frames = kFrames,
                                                                              .lead_frames = 0,
                                                                              .send_interval = 50ms,
                                                                              .extensible_header = false,
                                                                              .flac = true});
  std::vector<float> samples;
  std::uint32_t state = 1;
  for (std::size_t index = 0; index < kFrames * 2; ++index) {
    state = (state * kMultiplier) + kIncrement;
    // A whole number in [-16384, 16383]: exact as a float, exact as a 16-bit sample.
    samples.push_back(static_cast<float>(static_cast<int>((state >> 16U) & 0x7FFFU) - 16384) / kFullScale);
  }
  FOC_CHECK(stream->write(samples) == kFrames);
  stream->finish();

  const std::string path = server.publish(stream);
  FOC_CHECK(path.ends_with(".flac"));
  const std::string response = fetch(server.port(), "GET " + path + " HTTP/1.1\r\nHost: test\r\n\r\n");
  FOC_CHECK(response.starts_with("HTTP/1.1 200 OK\r\n"));
  FOC_CHECK(response.find("Content-Type: audio/flac\r\n") != std::string::npos);
  const std::size_t body_start = response.find("\r\n\r\n");
  FOC_CHECK(body_start != std::string::npos);
  if (body_start != std::string::npos) {
    const std::string_view body = std::string_view(response).substr(body_start + 4);
    constexpr std::size_t kStreamHeader = 42;  // "fLaC", a block header and the stream description
    FOC_CHECK(body.starts_with("fLaC"));
    FOC_CHECK(body.size() > kStreamHeader && body.size() < kFrames * 4);  // smaller than the PCM
    // The first frame starts right after: the sync code, fixed block size.
    FOC_CHECK(body.size() > kStreamHeader + 1 && static_cast<unsigned char>(body[kStreamHeader]) == 0xFF &&
              static_cast<unsigned char>(body[kStreamHeader + 1]) == 0xF8);
    std::array<char, MAX_PATH> dump{};
    const DWORD length =
        GetEnvironmentVariableA("FOC_FLAC_DUMP", dump.data(), static_cast<DWORD>(dump.size()));
    if (length > 0 && length < dump.size()) {
      std::ofstream(dump.data(), std::ios::binary)
          .write(body.data(), static_cast<std::streamsize>(body.size()));
    }
  }
  FOC_CHECK(stream->frames_read() == kFrames);
}

FOC_TEST(stream_server_rejects_what_it_does_not_serve) {
  StreamServer server(0, kThisPc);
  FOC_CHECK(server.ok());
  const auto stream =
      std::make_shared<PcmStream>(kFormat, PcmStream::Options{.capacity_frames = 16, .lead_frames = 0});
  const std::string path = server.publish(stream);

  FOC_CHECK(fetch(server.port(), "GET /stream/nope.wav HTTP/1.1\r\n\r\n").starts_with("HTTP/1.1 404 "));
  FOC_CHECK(fetch(server.port(), "GET / HTTP/1.1\r\n\r\n").starts_with("HTTP/1.1 404 "));
  FOC_CHECK(fetch(server.port(), "POST " + path + " HTTP/1.1\r\n\r\n").starts_with("HTTP/1.1 405 "));
  FOC_CHECK(fetch(server.port(), "garbage\r\n\r\n").starts_with("HTTP/1.1 400 "));

  // HEAD answers with headers only and does not consume the stream.
  const std::string head = fetch(server.port(), "HEAD " + path + " HTTP/1.1\r\n\r\n");
  FOC_CHECK(head.starts_with("HTTP/1.1 200 OK\r\n") && head.ends_with("\r\n\r\n"));

  // A withdrawn stream is gone.
  server.withdraw(path);
  FOC_CHECK(fetch(server.port(), "GET " + path + " HTTP/1.1\r\n\r\n").starts_with("HTTP/1.1 404 "));
}

std::shared_ptr<StreamServer::Resource> make_resource(std::string_view content_type,
                                                      std::string_view extension, std::string_view payload) {
  auto resource = std::make_shared<StreamServer::Resource>();
  resource->content_type = content_type;
  resource->extension = extension;
  std::vector<std::byte> bytes;
  for (const char ch : payload) {
    bytes.push_back(static_cast<std::byte>(ch));
  }
  resource->hold(std::move(bytes));
  return resource;
}

FOC_TEST(stream_server_serves_fixed_resources) {
  StreamServer server(0, kThisPc);
  FOC_CHECK(server.ok());
  const std::string path = server.publish_resource(make_resource("image/png", ".png", "not really a png"));
  FOC_CHECK(path.starts_with("/art/") && path.ends_with(".png"));

  const std::string response = fetch(server.port(), "GET " + path + " HTTP/1.1\r\n\r\n");
  FOC_CHECK(response.starts_with("HTTP/1.1 200 OK\r\n"));
  FOC_CHECK(response.find("Content-Type: image/png\r\n") != std::string::npos);
  FOC_CHECK(response.find("Content-Length: 16\r\n") != std::string::npos);
  FOC_CHECK(response.find("Cache-Control: public, max-age=3600\r\n") != std::string::npos);
  FOC_CHECK(response.ends_with("\r\n\r\nnot really a png"));

  const std::string head = fetch(server.port(), "HEAD " + path + " HTTP/1.1\r\n\r\n");
  FOC_CHECK(head.starts_with("HTTP/1.1 200 OK\r\n") && head.ends_with("\r\n\r\n"));

  server.withdraw(path);
  FOC_CHECK(fetch(server.port(), "GET " + path + " HTTP/1.1\r\n\r\n").starts_with("HTTP/1.1 404 "));
}

FOC_TEST(stream_server_addresses_resources_by_content) {
  StreamServer server(0, kThisPc);
  FOC_CHECK(server.ok());
  // Same bytes: same URL, however often they are published. Different bytes: never.
  const std::string first = server.publish_resource(make_resource("image/jpeg", ".jpg", "cover A"));
  const std::string again = server.publish_resource(make_resource("image/jpeg", ".jpg", "cover A"));
  const std::string other = server.publish_resource(make_resource("image/jpeg", ".jpg", "cover B"));
  FOC_CHECK(!first.empty() && first == again);
  FOC_CHECK(other != first);

  // Published twice, so it survives one withdrawal and is gone after the second.
  server.withdraw(first);
  FOC_CHECK(fetch(server.port(), "GET " + first + " HTTP/1.1\r\n\r\n").starts_with("HTTP/1.1 200 OK"));
  server.withdraw(first);
  FOC_CHECK(fetch(server.port(), "GET " + first + " HTTP/1.1\r\n\r\n").starts_with("HTTP/1.1 404 "));
  FOC_CHECK(fetch(server.port(), "GET " + other + " HTTP/1.1\r\n\r\n").starts_with("HTTP/1.1 200 OK"));
}

FOC_TEST(stream_server_holds_a_request_for_a_reserved_resource) {
  StreamServer server(0, kThisPc);
  FOC_CHECK(server.ok());
  const std::string reserved = server.reserve_resource();
  FOC_CHECK(reserved.starts_with("/art/"));

  // Content arrives 300 ms after the client asks: the answer must wait for it, and
  // then points at the content's own path.
  std::string content_path;
  std::thread supplier([&server, &reserved, &content_path] {
    std::this_thread::sleep_for(300ms);
    content_path = server.resolve_resource(reserved, make_resource("image/jpeg", ".jpg", "AAAAA"));
  });
  const auto asked = std::chrono::steady_clock::now();
  const std::string redirect = fetch(server.port(), "GET " + reserved + " HTTP/1.1\r\n\r\n");
  const auto waited = std::chrono::steady_clock::now() - asked;
  supplier.join();
  FOC_CHECK(waited >= 250ms);
  FOC_CHECK(redirect.starts_with("HTTP/1.1 302 Found\r\n"));
  FOC_CHECK(!content_path.empty() && content_path.ends_with(".jpg"));
  FOC_CHECK(redirect.find("Location: " + content_path + "\r\n") != std::string::npos);
  FOC_CHECK(redirect.find("Cache-Control: no-store\r\n") != std::string::npos);
  FOC_CHECK(fetch(server.port(), "GET " + content_path + " HTTP/1.1\r\n\r\n").ends_with("\r\n\r\nAAAAA"));

  // Withdrawing the reservation releases the content it pointed at.
  server.withdraw(reserved);
  FOC_CHECK(fetch(server.port(), "GET " + content_path + " HTTP/1.1\r\n\r\n").starts_with("HTTP/1.1 404 "));

  // Resolved with nothing: an immediate 404. Withdrawn while reserved: also 404.
  const std::string none = server.reserve_resource();
  FOC_CHECK(server.resolve_resource(none, nullptr).empty());
  FOC_CHECK(fetch(server.port(), "GET " + none + " HTTP/1.1\r\n\r\n").starts_with("HTTP/1.1 404 "));
  const std::string gone = server.reserve_resource();
  server.withdraw(gone);
  FOC_CHECK(fetch(server.port(), "GET " + gone + " HTTP/1.1\r\n\r\n").starts_with("HTTP/1.1 404 "));
}

// A picture made by an encoder, in shape (test_av_muxer.cpp): its parameter sets and a picture for a
// keyframe, a picture alone otherwise.
foc::video::EncodedFrame encoded_frame(std::uint64_t number, bool key) {
  foc::video::EncodedFrame made;
  made.number = number;
  made.key = key;
  std::vector<std::byte> bytes;
  const auto unit = [&bytes](std::initializer_list<int> values) {
    for (const int value : {0, 0, 1}) {
      bytes.push_back(static_cast<std::byte>(value));
    }
    for (const int value : values) {
      bytes.push_back(static_cast<std::byte>(value));
    }
  };
  if (key) {
    unit({0x67, 0x64, 0x00, 0x2A, 0xAC});
    unit({0x68, 0xEE, 0x3C});
    unit({0x65, 0x11, 0x22, 0x33});
  } else {
    unit({0x41, 0x44, 0x55});
  }
  made.bytes = foc::RingBytes(std::move(bytes));
  return made;
}

// A start's filler (PcmStream::plan_filler): one top-level 'free' box of zeros - every MP4 reader skips
// it - after at least one whole fragment, never before one, sized so that what the stream was sent reaches
// the plan's bytes, and counted as delivered.
FOC_TEST(stream_server_sends_a_starts_filler_as_one_box_between_others) {
  constexpr PcmFormat kCd{.sample_rate = 44100, .channels = 2, .bits_per_sample = 16};
  constexpr std::uint64_t kPlanned = 400'000;
  constexpr std::size_t kTwoSeconds = 88'200;
  StreamServer server(0, kThisPc);
  const auto video = std::make_shared<foc::video::VideoFrames>(1920, 1080, 60, 600);
  for (std::uint64_t number = 0; number < 120; ++number) {
    video->push(encoded_frame(number, number % 60 == 0));
  }
  const auto stream = std::make_shared<PcmStream>(
      kCd, PcmStream::Options{.capacity_frames = kTwoSeconds, .lead_frames = 0}, video);
  const std::vector<float> samples(kTwoSeconds * 2, 0.0F);
  FOC_CHECK(stream->write(samples) == kTwoSeconds);
  stream->finish();
  stream->plan_filler({.bytes = kPlanned, .after_sound = 0, .after_picture = 0});
  const std::string path = server.publish(stream);
  FOC_CHECK(path.ends_with(".mp4"));
  const std::string response = fetch(server.port(), "GET " + path + " HTTP/1.1\r\nHost: test\r\n\r\n");
  const std::size_t body_start = response.find("\r\n\r\n");
  FOC_CHECK(response.starts_with("HTTP/1.1 200 OK\r\n") && body_start != std::string::npos);
  if (body_start == std::string::npos) {
    return;
  }
  const std::string_view body = std::string_view(response).substr(body_start + 4);
  std::vector<std::string> kinds;
  std::size_t at = 0;
  std::uint64_t filler_size = 0;
  std::uint64_t before_filler = 0;  // the stream's sends before it: what the plan counts
  bool zeros = true;
  while (at + 8 <= body.size()) {
    std::uint64_t size = 0;
    for (std::size_t index = 0; index < 4; ++index) {
      size = (size << 8U) | static_cast<unsigned char>(body.at(at + index));
    }
    const std::string kind(body.substr(at + 4, 4));
    if (size < 8 || at + size > body.size()) {
      break;
    }
    if (kind != "free" && kind != "ftyp" && kind != "moov" && filler_size == 0) {
      before_filler += size;
    }
    if (kind == "free") {
      filler_size = size;
      zeros = body.substr(at + 8, static_cast<std::size_t>(size - 8)).find_first_not_of('\0') ==
              std::string_view::npos;
    }
    kinds.push_back(kind);
    at += size;
  }
  FOC_CHECK(at == body.size());  // whole boxes, end to end
  FOC_CHECK(kinds.size() >= 5 && kinds.at(0) == "ftyp" && kinds.at(1) == "moov");
  FOC_CHECK(kinds.size() >= 5 && kinds.at(2) == "moof" && kinds.at(3) == "mdat");  // a fragment first
  FOC_CHECK(std::ranges::count(kinds, std::string("free")) == 1);                  // once
  // What the device acknowledged is told a moment after it arrives (the sender looks every few ms).
  constexpr int kTries = 200;
  for (int tries = 0; tries < kTries && !stream->filler_report().acknowledged; ++tries) {
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  // Sized on what the device had acknowledged as it was due: at most what was sent before it.
  const PcmStream::FillerReport report = stream->filler_report();
  FOC_CHECK(report.had.bytes > 0 && report.had.bytes <= before_filler);
  FOC_CHECK(filler_size == kPlanned - report.had.bytes && report.bytes == filler_size && zeros);
  FOC_CHECK(report.began && report.ended && *report.ended >= *report.began);
  FOC_CHECK(report.acknowledged && report.ended && *report.acknowledged >= *report.ended);
  FOC_CHECK(stream->delivered().bytes >= kPlanned && !stream->take_due_filler());
}

FOC_TEST(stream_server_stops_with_a_connection_open) {
  const auto stream =
      std::make_shared<PcmStream>(kFormat, PcmStream::Options{.capacity_frames = 16, .lead_frames = 0});
  const foc::WinsockSession winsock;
  const foc::Socket client(socket(AF_INET, SOCK_STREAM, IPPROTO_TCP));
  const auto started = std::chrono::steady_clock::now();
  {
    StreamServer server(0, kThisPc);
    const std::string path = server.publish(stream);
    const std::vector<foc::SocketAddress> addresses = foc::resolve_host("127.0.0.1", server.port());
    FOC_CHECK(!addresses.empty() &&
              connect(client.get(), addresses.front().data(), addresses.front().length()) == 0);
    const std::string request = "GET " + path + " HTTP/1.1\r\n\r\n";
    send(client.get(), request.data(), static_cast<int>(request.size()), 0);
    std::array<char, 16> first{};
    FOC_CHECK(recv(client.get(), first.data(), static_cast<int>(first.size()), 0) > 0);
    // The stream never ends; destroying the server must still return promptly.
  }
  FOC_CHECK(std::chrono::steady_clock::now() - started < 3s);
}

// This computer's address toward a peer, as the routes are: toward loopback, loopback.
// (A network change is noticed by this address changing.)
FOC_TEST(net_local_address_toward_a_peer) {
  const foc::WinsockSession winsock;
  const std::vector<foc::SocketAddress> loopback = foc::resolve_host("127.0.0.1", 8009);
  FOC_CHECK(!loopback.empty());
  if (loopback.empty()) {
    return;
  }
  const std::optional<foc::SocketAddress> local = foc::local_address_toward(loopback.front());
  FOC_CHECK(local.has_value() && local->url_host() == "127.0.0.1");
  FOC_CHECK(!foc::local_address_toward(foc::SocketAddress{}).has_value());
}

}  // namespace
