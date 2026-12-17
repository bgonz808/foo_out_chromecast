// What exists and in which state (core/diagnostics/holdings.h), and the waits that decide
// it (core/timing/delays.h): the record a page and a trace are read from must say what
// happened, once, in order; a delay must stay within its bounds whatever it is set to.
#include <chrono>
#include <cstddef>
#include <string>

#include "core/diagnostics/holdings.h"
#include "core/timing/delays.h"
#include "testing.h"

namespace {

namespace holdings = foc::holdings;
namespace delays = foc::delays;
using std::chrono::milliseconds;
using std::chrono::minutes;
using std::chrono::seconds;

FOC_TEST(holdings_tell_each_change_once_in_order) {
  holdings::reset();
  holdings::set(holdings::Part::Encoder, holdings::State::SettingUp, "a stream");
  holdings::set(holdings::Part::Encoder, holdings::State::InUse, "started");
  // The same state again: its reason and its time change, nothing is told.
  holdings::set(holdings::Part::Encoder, holdings::State::InUse, "still");
  holdings::note(holdings::Part::Encoder, "first frame out");
  holdings::set(holdings::Part::Encoder, holdings::State::Kept, "no stream",
                holdings::Clock::now() + seconds(15));
  const holdings::Snapshot now = holdings::snapshot();
  FOC_CHECK(now.changes.size() == 4);
  FOC_CHECK(now.changes.at(0).from == holdings::State::None &&
            now.changes.at(0).to == holdings::State::SettingUp);
  FOC_CHECK(now.changes.at(1).to == holdings::State::InUse);
  FOC_CHECK(now.changes.at(2).from == now.changes.at(2).to);  // the note
  FOC_CHECK(now.changes.at(3).to == holdings::State::Kept);
  const holdings::Row& row = now.rows.at(static_cast<std::size_t>(holdings::Part::Encoder));
  FOC_CHECK(row.state == holdings::State::Kept && row.why == "no stream" && row.until.has_value());
  FOC_CHECK(now.rows.at(static_cast<std::size_t>(holdings::Part::Session)).state == holdings::State::None);
  FOC_CHECK(holdings::text(now.changes.at(1)).view().starts_with("Encoder: setting up -> in use after "));
  FOC_CHECK(holdings::text(now.changes.at(1)).view().ends_with("(started)"));
  FOC_CHECK(holdings::text(now.changes.at(2)).view().starts_with("Encoder: first frame out (in use for "));
  holdings::reset();
}

FOC_TEST(holdings_remember_only_the_last_changes) {
  holdings::reset();
  for (std::size_t round = 0; round < holdings::kChanges; ++round) {
    holdings::set(holdings::Part::Picture, holdings::State::InUse);
    holdings::set(holdings::Part::Picture, holdings::State::Kept);
  }
  FOC_CHECK(holdings::snapshot().changes.size() == holdings::kChanges);
  holdings::reset();
  FOC_CHECK(holdings::snapshot().changes.empty());
}

namespace {
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): the listener is a plain function
int g_told = 0;
void count(const holdings::Change& /*change*/) {
  ++g_told;
}
}  // namespace

FOC_TEST(holdings_tell_a_listener) {
  holdings::reset();
  g_told = 0;
  holdings::set_listener(&count);
  holdings::set(holdings::Part::Server, holdings::State::InUse);
  holdings::set(holdings::Part::Server, holdings::State::InUse);  // no change
  holdings::note(holdings::Part::Server, "a request");
  holdings::set_listener(nullptr);
  holdings::set(holdings::Part::Server, holdings::State::None);
  FOC_CHECK(g_told == 2);
  holdings::reset();
}

FOC_TEST(delays_stay_within_their_bounds_and_step_along_the_page_s_values) {
  using delays::Delay;
  const milliseconds before = delays::get(Delay::PictureRest);
  FOC_CHECK(before == delays::about(Delay::PictureRest).usual);
  FOC_CHECK(delays::set(Delay::PictureRest, milliseconds(0)) == delays::about(Delay::PictureRest).least);
  FOC_CHECK(delays::set(Delay::PictureRest, minutes(600)) == delays::about(Delay::PictureRest).most);
  FOC_CHECK(delays::set(Delay::PictureRest, seconds(7)) == seconds(7));
  FOC_CHECK(delays::get(Delay::PictureRest) == seconds(7));
  delays::set(Delay::PictureRest, before);
  // The picture is kept 30 s after its output closes (0.0.98; none before): a start
  // within it costs nothing. None is still allowed.
  FOC_CHECK(delays::about(Delay::PictureAfterOutput).usual == seconds(30));
  FOC_CHECK(delays::about(Delay::PictureAfterOutput).least == milliseconds(0));
  FOC_CHECK(delays::get(Delay::PictureAfterOutput) == seconds(30));
  // Steps: to the next value of the page's row, from a value between two of them too.
  FOC_CHECK(delays::stepped(Delay::PictureAfterOutput, seconds(0), 1) == milliseconds(500));
  FOC_CHECK(delays::stepped(Delay::PictureAfterOutput, seconds(15), 1) == seconds(30));
  FOC_CHECK(delays::stepped(Delay::PictureAfterOutput, seconds(15), -1) == seconds(10));
  FOC_CHECK(delays::stepped(Delay::PictureAfterOutput, seconds(7), 1) == seconds(10));
  FOC_CHECK(delays::stepped(Delay::PictureAfterOutput, seconds(7), -1) == seconds(5));
  FOC_CHECK(delays::stepped(Delay::PictureAfterOutput, seconds(0), -1) == seconds(0));
  FOC_CHECK(delays::stepped(Delay::PictureRest, seconds(1), -1) == seconds(1));  // its least
  FOC_CHECK(delays::stepped(Delay::PictureRest, minutes(5), 1) == minutes(5));   // its most
  FOC_CHECK(delays::text(milliseconds(0)) == "none");
  FOC_CHECK(delays::text(milliseconds(500)) == "0.5 s");
  FOC_CHECK(delays::text(seconds(15)) == "15 s");
  FOC_CHECK(delays::text(minutes(2)) == "2 m");
  FOC_CHECK(delays::setting_name(Delay::PictureAfterOutput) ==
            "foo_out_chromecast.delay.picture_after_output_ms");
  // The session's wait is one of the table: its own name in the configuration, none
  // allowed (closed with the output, as before 0.0.69), and never longer than the
  // receiver's own idle timeout would let it be of use.
  FOC_CHECK(delays::setting_name(Delay::SessionAfterOutput) ==
            "foo_out_chromecast.delay.session_after_output_ms");
  FOC_CHECK(delays::about(Delay::SessionAfterOutput).least == milliseconds(0));
  FOC_CHECK(delays::about(Delay::SessionAfterOutput).most == minutes(5));
  const milliseconds session = delays::get(Delay::SessionAfterOutput);
  FOC_CHECK(delays::set(Delay::SessionAfterOutput, seconds(-3)) == milliseconds(0));
  FOC_CHECK(delays::set(Delay::SessionAfterOutput, minutes(60)) == minutes(5));
  delays::set(Delay::SessionAfterOutput, session);
  // Nothing held for ever: the card's device and the covers each have a wait, never none
  // (let go at once would make them again for every picture, every track) and never past
  // five minutes.
  for (const Delay held : {Delay::CardDevice, Delay::Covers}) {
    FOC_CHECK(delays::about(held).least > milliseconds(0));
    FOC_CHECK(delays::about(held).most <= minutes(5));
    FOC_CHECK(delays::get(held) >= delays::about(held).least &&
              delays::get(held) <= delays::about(held).most);
  }
  FOC_CHECK(static_cast<std::size_t>(Delay::Covers) + 1 == delays::kDelays);
}

}  // namespace
