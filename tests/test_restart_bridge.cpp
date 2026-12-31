// How much the device is sent ahead of a restart (core/timing/restart_bridge.h).
#include "core/timing/restart_bridge.h"
#include "testing.h"

namespace {

using foc::restart_bridge::decode;
using foc::restart_bridge::encode;
using foc::restart_bridge::History;
using foc::restart_bridge::target_ms;
using foc::restart_bridge::with;

FOC_TEST(restart_bridge_is_sized_by_the_players_own_longest_recent_restart) {
  // 2.5 s restarts: the least guard (1.5 s) on top.
  FOC_CHECK(target_ms(History{2540, 2680, 0, 0}, 180) == 4180);
  // A slow player: a quarter on top.
  FOC_CHECK(target_ms(History{9000, 12000, 8000, 0}, 180) == 15000);
  // Never less than 4 s, never more than 30 s.
  FOC_CHECK(target_ms(History{1200, 0, 0, 0}, 180) == 4000);
  FOC_CHECK(target_ms(History{40000, 0, 0, 0}, 180) == 30000);
}

FOC_TEST(restart_bridge_before_any_restart_goes_by_this_runs_startup) {
  FOC_CHECK(target_ms(History{}, 180) == 4360);
  FOC_CHECK(target_ms(History{}, 5000) == 14000);
  FOC_CHECK(target_ms(History{}, 0) == 4000);
  FOC_CHECK(target_ms(History{}, 120000) == 30000);
}

FOC_TEST(restart_bridge_keeps_the_last_four_restarts_newest_first) {
  History history{};
  for (const std::uint32_t ms : {1000U, 2000U, 3000U, 4000U, 5000U}) {
    history = with(history, ms);
  }
  FOC_CHECK((history == History{5000, 4000, 3000, 2000}));
  FOC_CHECK(with(history, 0) == history);
  FOC_CHECK(with(history, 90000) == history);  // foobar2000 was simply opened later
}

FOC_TEST(restart_bridge_history_survives_the_configuration) {
  const History history{2540, 2680, 0, 0};
  FOC_CHECK(encode(history) == "2540,2680,0,0");
  FOC_CHECK(decode(encode(history)) == history);
  FOC_CHECK(decode("") == History{});
  FOC_CHECK(decode("2540") == (History{2540, 0, 0, 0}));
  FOC_CHECK(decode("2540,x") == History{});
  FOC_CHECK(decode("1,2,3,4,5") == (History{1, 2, 3, 4}));
}

}  // namespace
