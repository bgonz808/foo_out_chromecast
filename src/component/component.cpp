// Component identity and process-lifetime hooks.
#include <SDK/foobar2000.h>

#include <string>
#include <string_view>

#include "core/diagnostics/holdings.h"
#include "core/diagnostics/resource_sampler.h"
#include "core/log.h"
#include "core/trace.h"
#include "core/video/encode/video_encoder.h"
#include "cover_art.h"
#include "device_directory.h"
#include "foc_version.h"
#include "restart/restart_report.h"
#include "restart/startup_stages.h"
#include "session/session_keeper.h"
#include "settings.h"
#include "video/picture_keeper.h"
#include "video/video_board.h"

// The SDK's registration macros expand to code this project's lint rules would
// reject (static non-const objects, unnamed-namespace classes with virtuals...).
// NOLINTBEGIN
#ifdef __clang__
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wstring-conversion"
#endif
DECLARE_COMPONENT_VERSION("Chromecast Output", FOC_VERSION_STRING,
                          "Plays to Google Cast devices (Chromecast, Nest speakers and displays, "
                          "Cast-enabled TVs and speaker groups) on the local network.\n\n"
                          "Pick a device under Preferences > Playback > Output.\n"
                          "Options: Preferences > Advanced > Playback > Chromecast output.\n\n"
                          "The device fetches the audio from this computer over HTTP; allow foobar2000 "
                          "through Windows Firewall on private networks when prompted.\n\n"
                          "Audio rate shedding after the lossyFLAC method of David Robinson, as Nick "
                          "Currie developed it in lossyWAV, with noise shaping after Sebastian "
                          "Gesemann's.");

VALIDATE_COMPONENT_FILENAME("foo_out_chromecast.dll");
#ifdef __clang__
#pragma clang diagnostic pop
#endif
// NOLINTEND

namespace foc {
namespace {

void apply_log_level() {
  set_log_level(settings::debug_logging() ? LogLevel::Debug : LogLevel::Info);
}

class Lifetime : public initquit {
 public:
  void on_init() override {
    apply_log_level();
    set_log_sink([](LogLevel level, std::string_view message) {
      const std::string line = "Chromecast: " + std::string(message);
      if (level == LogLevel::Error) {
        console::error(line.c_str());
      } else if (level == LogLevel::Warning) {
        console::warning(line.c_str());
      } else {
        console::print(line.c_str());
      }
    });
    // The Resources event, while a trace asks for it (resource_sampler.h).
    trace::set_enable_listener(&resource_sampler::follow);
    // What is written once a run, again for a trace that begins later.
    trace::set_rundown([]() noexcept {
      startup_stages::trace_again();
      restart_report::trace_again();
    });
    trace::start();
    settings::load_delays();
    // Every change of what exists (holdings.h) is an ETW event already; with the events'
    // file on (a test aid) it is a line there too.
    holdings::set_listener([](const holdings::Change& change) {
      VideoBoard::instance().add_to_file(say("Resources: {}", holdings::text(change)));
    });
    // Another output, another device, other output settings: what was kept for the next
    // start (the picture, the device's session) was kept for a start that will not come.
    output_manager_v2::get()->addCallbackPermanent([] {
      PictureKeeper::instance().let_go();
      SessionKeeper::instance().let_go();
    });
    DeviceDirectory::instance().start();
  }

  void on_quit() override {
    PictureKeeper::instance().let_go();  // while the visualizer it hosts can still be closed
    SessionKeeper::instance().let_go();
    let_go_covers();
    video::let_resting_encoders_go();  // (after the pictures above have closed their encoders)
    holdings::set_listener(nullptr);
    DeviceDirectory::instance().stop();
    trace::stop();
    // The console is going away; make sure no worker thread logs into it.
    set_log_sink({});
  }
};

initquit_factory_t<Lifetime> g_lifetime;

}  // namespace
}  // namespace foc
