// Unit tests for passive-mode decision logic: FCC transmit checks, goal
// scoring, retry budgets and StationTracker pileup/busy tracking.
//
// Plain executable (no test framework): prints each failure and exits
// non-zero if any check fails.

#include <cstdio>
#include <QString>

#include "FccCompliance.h"
#include "PassiveGoal.h"
#include "StationTracker.h"
#include "PowerMonitor.h"
#include "BandPlanner.h"
#include "AwardNeeds.h"
#include "AwardSpotter.h"
#include "QuietFreq.h"
#include <QDateTime>
#include <cmath>

namespace
{
  int g_failures = 0;
  int g_checks = 0;

  void check (bool ok, char const * what, int line)
  {
    ++g_checks;
    if (!ok) {
      ++g_failures;
      std::printf ("FAIL line %d: %s\n", line, what);
    }
  }
#define CHECK(expr) check ((expr), #expr, __LINE__)

  using namespace FccCompliance;
  using PassiveGoal::Goal;
  using PassiveGoal::Features;

  bool tx_ok (qint64 dial, int audio, QString const& mode, LicenseClass lc,
              bool automatic = false, bool cq = false, bool tune = false)
  {
    return check_transmission (dial, audio, mode, tune, automatic, cq, lc).allowed;
  }

  void test_privileges ()
  {
    // Standard FT8 dial frequencies, typical 300-2700 Hz offsets.
    CHECK (tx_ok (14074000, 1500, "FT8", LicenseClass::General));
    CHECK (tx_ok (7074000, 2500, "FT8", LicenseClass::General));
    CHECK (tx_ok (3573000, 1000, "FT8", LicenseClass::General));
    CHECK (tx_ok (10136000, 1200, "FT8", LicenseClass::General));
    CHECK (tx_ok (18100000, 1200, "FT8", LicenseClass::General));
    CHECK (tx_ok (21074000, 1200, "FT8", LicenseClass::General));
    CHECK (tx_ok (24915000, 1200, "FT8", LicenseClass::General));
    CHECK (tx_ok (28074000, 1200, "FT8", LicenseClass::General));
    CHECK (tx_ok (1840000, 1200, "FT8", LicenseClass::General));
    CHECK (tx_ok (50313000, 1200, "FT8", LicenseClass::General));

    // Technician: no HF data except 10 m.
    CHECK (!tx_ok (14074000, 1500, "FT8", LicenseClass::Technician));
    CHECK (!tx_ok (7074000, 1500, "FT8", LicenseClass::Technician));
    CHECK (tx_ok (28074000, 1500, "FT8", LicenseClass::Technician));
    CHECK (tx_ok (50313000, 1500, "FT8", LicenseClass::Technician));
    CHECK (tx_ok (144174000, 1500, "FT8", LicenseClass::Technician));

    // Extra-only slices.
    CHECK (!tx_ok (14010000, 1000, "FT8", LicenseClass::General));
    CHECK (tx_ok (14010000, 1000, "FT8", LicenseClass::Extra));
    CHECK (!tx_ok (7010000, 1000, "FT8", LicenseClass::Advanced));
    // Straddling the Extra/General edge is fine for Extra.
    CHECK (tx_ok (14024000, 980, "FT8", LicenseClass::Extra));
    CHECK (!tx_ok (14024000, 980, "FT8", LicenseClass::General));

    // Top band edges: data stops at 14.150 / 7.125 / 3.600 MHz.
    CHECK (!tx_ok (14149000, 990, "FT8", LicenseClass::Extra));
    CHECK (tx_ok (14149000, 900, "FT8", LicenseClass::Extra));
    CHECK (!tx_ok (3599000, 980, "FT8", LicenseClass::Extra));

    // Out of band entirely.
    CHECK (!tx_ok (14400000, 1000, "FT8", LicenseClass::Extra));

    // Not enforced: anything goes on the privilege check.
    CHECK (tx_ok (14400000, 1000, "FT8", LicenseClass::NotEnforced));

    // 60 m: General+, signal inside a channel. 5357 kHz dial + 1500 Hz is
    // the channel center (5358.5 kHz).
    CHECK (tx_ok (5357000, 1500, "FT8", LicenseClass::General));
    CHECK (tx_ok (5357000, 2800, "FT8", LicenseClass::General));
    CHECK (!tx_ok (5357000, 50, "FT8", LicenseClass::General));
    CHECK (!tx_ok (5357000, 1500, "FT8", LicenseClass::Technician));

    // Tune carrier counts too.
    CHECK (!tx_ok (14074000, 1500, "FT8", LicenseClass::Technician, false, false, true));
    // 12-18 02:52Z: rig unplugged, dial read 0 Hz. Hold TX, but flag it as an
    // unknown frequency, not a privilege violation.
    {
      auto r = check_transmission (0, 2175, "FT8", false, true, false, LicenseClass::General);
      CHECK (!r.allowed);
      CHECK (r.frequency_unknown);
      auto ok = check_transmission (7074000, 2175, "FT8", false, true, false, LicenseClass::General);
      CHECK (ok.allowed && !ok.frequency_unknown);
      auto bad = check_transmission (14010000, 1000, "FT8", false, false, false, LicenseClass::General);
      CHECK (!bad.allowed && !bad.frequency_unknown);
    }
  }

  void test_automatic_control ()
  {
    CHECK (automatic_control (50313000, 50314000) == AutoControl::Full);
    CHECK (automatic_control (14096000, 14096050) == AutoControl::Full);
    CHECK (automatic_control (14075500, 14075550) == AutoControl::RespondingOnly);
    CHECK (automatic_control (5358500, 5358550) == AutoControl::Prohibited);

    // Answering on 20 m unattended is allowed; calling CQ is not.
    CHECK (tx_ok (14074000, 1500, "FT8", LicenseClass::General, true, false));
    CHECK (!tx_ok (14074000, 1500, "FT8", LicenseClass::General, true, true));
    // On 6 m automatic control is fully allowed, CQ included.
    CHECK (tx_ok (50313000, 1500, "FT8", LicenseClass::General, true, true));
    // 60 m never under automatic control.
    CHECK (!tx_ok (5357000, 1500, "FT8", LicenseClass::General, true, false));
    // Unattended tune on HF is refused.
    CHECK (!tx_ok (14074000, 1500, "FT8", LicenseClass::General, true, false, true));

    // Where an unattended band-change tune can go instead: a 97.221(b) segment.
    CHECK (auto_control_tune_frequency (14074000, LicenseClass::General) == 14097250);
    CHECK (auto_control_tune_frequency (7074000, LicenseClass::General) == 7102500);
    CHECK (auto_control_tune_frequency (3573000, LicenseClass::General) == 3592500);
    CHECK (auto_control_tune_frequency (18100000, LicenseClass::General) == 18107500);
    CHECK (auto_control_tune_frequency (28074000, LicenseClass::General) == 28154500);
    CHECK (auto_control_tune_frequency (5357000, LicenseClass::General) == 0);   // 60 m: none
    CHECK (auto_control_tune_frequency (7074000, LicenseClass::Technician) == 0); // no 40 m data privileges
    CHECK (tx_ok (auto_control_tune_frequency (14074000, LicenseClass::General), 0, "FT8", LicenseClass::General, true, false, true));

    // Reasons are filled in.
    auto r = check_transmission (14074000, 1500, "FT8", false, true, true, LicenseClass::General);
    CHECK (!r.allowed && r.reason.contains ("97.221"));
  }

  Features base_station ()
  {
    Features f;
    f.prio = 1;
    f.age_sec = 10;
    f.snr_avg = -12;
    return f;
  }

  void test_goal_scoring ()
  {
    // NewDxcc: a weak new entity beats a loud worked one.
    Features loud = base_station ();
    loud.snr_avg = 0; loud.active_operator = true;
    Features dx = base_station ();
    dx.snr_avg = -20; dx.new_dxcc = true;
    CHECK (PassiveGoal::score (Goal::NewDxcc, dx) > PassiveGoal::score (Goal::NewDxcc, loud));

    // MaxQsoRate: the loud idle operator beats the weak new entity.
    CHECK (PassiveGoal::score (Goal::MaxQsoRate, loud) > PassiveGoal::score (Goal::MaxQsoRate, dx));

    // MaxQsoRate: a pileup costs more than it does in Balanced.
    Features piled = loud; piled.pileup = 4;
    int rate_drop = PassiveGoal::score (Goal::MaxQsoRate, loud) - PassiveGoal::score (Goal::MaxQsoRate, piled);
    int bal_drop = PassiveGoal::score (Goal::Balanced, loud) - PassiveGoal::score (Goal::Balanced, piled);
    CHECK (rate_drop > bal_drop);

    // Busy is a heavy penalty for every goal.
    for (int g = 0; g < PassiveGoal::kGoalCount; ++g) {
      Features busy = loud; busy.busy = true;
      CHECK (PassiveGoal::score (Goal (g), busy) < PassiveGoal::score (Goal (g), loud));
    }

    // NewRegions: a new CQ zone beats a new call.
    Features zone = base_station (); zone.new_cqz = true;
    Features call = base_station (); call.new_call = true;
    CHECK (PassiveGoal::score (Goal::NewRegions, zone) > PassiveGoal::score (Goal::NewRegions, call));
    // NewCalls: the reverse.
    CHECK (PassiveGoal::score (Goal::NewCalls, call) > PassiveGoal::score (Goal::NewCalls, zone));

    // LongDistance: farther wins.
    Features near = base_station (); near.distance_km = 1500;
    Features far = base_station (); far.distance_km = 14000;
    CHECK (PassiveGoal::score (Goal::LongDistance, far) > PassiveGoal::score (Goal::LongDistance, near));

    // Region penalty never hides a needed DXCC in NewDxcc.
    Features dx_unheard = dx; dx_unheard.region_hears_us = -1;
    CHECK (PassiveGoal::score (Goal::NewDxcc, dx_unheard) == PassiveGoal::score (Goal::NewDxcc, dx));

    // Balanced keeps the old rule: region penalty only for plain stations.
    Features wanted = base_station (); wanted.prio = 20; wanted.region_hears_us = -1;
    Features wanted_heard = wanted; wanted_heard.region_hears_us = 0;
    CHECK (PassiveGoal::score (Goal::Balanced, wanted) == PassiveGoal::score (Goal::Balanced, wanted_heard));

    // Pinned always wins.
    Features pinned = base_station (); pinned.pinned = true; pinned.busy = true;
    CHECK (PassiveGoal::score (Goal::MaxQsoRate, pinned) == 10000);

    // Repeated unanswered calls lower the score (fatigue).
    Features tired = loud; tired.unanswered_calls = 3;
    CHECK (PassiveGoal::score (Goal::Balanced, tired) < PassiveGoal::score (Goal::Balanced, loud));
  }

  void test_retry_budget ()
  {
    Features plain = base_station ();
    Features dx = base_station (); dx.new_dxcc = true;
    CHECK (PassiveGoal::retry_budget (Goal::Balanced, plain, 5) == 5);
    CHECK (PassiveGoal::retry_budget (Goal::MaxQsoRate, plain, 5) == 4);
    CHECK (PassiveGoal::retry_budget (Goal::MaxQsoRate, plain, 1) == 2);
    CHECK (PassiveGoal::retry_budget (Goal::NewDxcc, dx, 5) == 9);
    CHECK (PassiveGoal::retry_budget (Goal::NewDxcc, plain, 5) == 4);
    CHECK (PassiveGoal::retry_budget (Goal::NewDxcc, dx, 20) == 12);   // capped

    // Fast pace: with other stations waiting, fewer calls each.
    CHECK (PassiveGoal::retry_budget (Goal::Balanced, plain, 6, 0) == 6);
    CHECK (PassiveGoal::retry_budget (Goal::Balanced, plain, 6, 1) == 6);   // one waiting is not a queue
    CHECK (PassiveGoal::retry_budget (Goal::Balanced, plain, 6, 2) == 3);
    CHECK (PassiveGoal::retry_budget (Goal::Balanced, plain, 6, 5) == 2);
    CHECK (PassiveGoal::retry_budget (Goal::Balanced, plain, 1, 5) == 1);   // never raised
    CHECK (PassiveGoal::retry_budget (Goal::NewDxcc, dx, 5, 5) == 4);       // goal targets keep a little more
    Features need = base_station (); need.award_need = "WAS: Hawaii";
    CHECK (PassiveGoal::retry_budget (Goal::Balanced, need, 6, 9) == 12);   // award targets keep all of it
  }

  void test_goal_keys ()
  {
    for (int g = 0; g < PassiveGoal::kGoalCount; ++g) {
      CHECK (PassiveGoal::goal_from_key (PassiveGoal::goal_key (Goal (g))) == Goal (g));
    }
    CHECK (PassiveGoal::goal_from_key ("nonsense") == Goal::Balanced);
  }

  void test_station_tracker ()
  {
    StationTracker t;
    qint64 now = 1000000;
    // DX CQs, then three stations call it, then it answers one of them.
    t.note_decode ("JA1ABC", "", "KO4KUW", true, -10, "PM95", now);
    t.note_decode ("W1AAA", "JA1ABC", "KO4KUW", false, -5, "FN42", now + 1000);
    t.note_decode ("W2BBB", "JA1ABC", "KO4KUW", false, -5, "FN31", now + 2000);
    t.note_decode ("W3CCC", "JA1ABC", "KO4KUW", false, -5, "FM19", now + 3000);
    CHECK (t.pileup ("JA1ABC", now + 4000) == 3);
    t.note_decode ("JA1ABC", "W1AAA", "KO4KUW", false, -10, "", now + 15000);
    // W1AAA is now the partner and no longer counts as queued.
    CHECK (t.pileup ("JA1ABC", now + 16000) == 2);
    CHECK (t.is_busy_now ("JA1ABC", now + 16000));
    // Old callers age out of the window.
    CHECK (t.pileup ("JA1ABC", now + 120000) == 0);
    // A fresh CQ clears busy.
    t.note_decode ("JA1ABC", "", "KO4KUW", true, -10, "PM95", now + 60000);
    CHECK (!t.is_busy_now ("JA1ABC", now + 61000));

    // Replies to us are counted.
    t.note_decode ("JA1ABC", "KO4KUW", "KO4KUW", false, -10, "", now + 75000);
    CHECK (t.get ("JA1ABC").times_replied_to_us == 1);

    // Prune drops old entries.
    t.prune (now + 3 * 3600 * 1000, 120);
    CHECK (!t.has ("JA1ABC"));
  }
}

static void test_power_monitor ()
{
  using V = PowerMonitor::Verdict;
  PowerMonitor m;
  // Rig that never reports power: never trips.
  CHECK (m.end_tx ("20m", 0) == V::NoData);
  CHECK (m.end_tx ("20m", 0) == V::NoData);
  // KX2 at 10 W on 20 m: first reading sets the baseline.
  CHECK (m.end_tx ("20m", 10000) == V::NoData);
  CHECK (m.end_tx ("20m", 9800) == V::Ok);
  // Small drop (battery sag) is fine and follows the baseline.
  CHECK (m.end_tx ("20m", 8000) == V::Ok);
  CHECK (m.baseline_mw ("20m") < 10000 && m.baseline_mw ("20m") > 8000);
  // SWR fold-back to ~2 W: three low TXs in a row trip.
  CHECK (m.end_tx ("20m", 2000) == V::Low);
  CHECK (m.end_tx ("20m", 1500) == V::Low);
  CHECK (m.end_tx ("20m", 0) == V::Tripped);
  // A good TX clears the streak.
  m.clear_streak ();
  CHECK (m.end_tx ("20m", 9500) == V::Ok);
  CHECK (m.streak () == 0);
  // One low TX between good ones never trips.
  CHECK (m.end_tx ("20m", 1000) == V::Low);
  CHECK (m.end_tx ("20m", 9000) == V::Ok);
  CHECK (m.streak () == 0);
  // Baselines are per band (KX2 PC max differs by band).
  CHECK (m.end_tx ("40m", 12000) == V::NoData);
  CHECK (m.end_tx ("40m", 11000) == V::Ok);
  m.reset ();
  CHECK (m.baseline_mw ("20m") == 0.);
}

static void test_band_planner ()
{
  using namespace BandPlanner;
  double lat = 0, lon = 0;
  CHECK (grid_to_latlon ("FM14bg", lat, lon));
  CHECK (lat > 34. && lat < 35. && lon > -78. && lon < -77.);
  CHECK (grid_to_latlon ("JO65", lat, lon));
  CHECK (std::fabs (lat - 55.5) < 0.01 && std::fabs (lon - 13.) < 0.01);
  CHECK (!grid_to_latlon ("ZZ99", lat, lon));
  CHECK (!grid_to_latlon ("FM", lat, lon));

  // FM14 (North Carolina coast): noon local ~17:00 UTC, midnight ~05:00 UTC.
  grid_to_latlon ("FM14", lat, lon);
  QDateTime noon (QDate (2026, 12, 8), QTime (17, 0), Qt::UTC);
  QDateTime night (QDate (2026, 12, 8), QTime (5, 0), Qt::UTC);
  QDateTime summer_noon (QDate (2026, 6, 21), QTime (17, 0), Qt::UTC);
  CHECK (sun_elevation_deg (lat, lon, noon) > 25. && sun_elevation_deg (lat, lon, noon) < 40.);
  CHECK (sun_elevation_deg (lat, lon, summer_noon) > 70.);
  CHECK (sun_elevation_deg (lat, lon, night) < -40.);

  Solar quiet; quiet.valid = true; quiet.sfi = 120; quiet.kp = 1.7;
  QList<QString> bands {"80m", "40m", "30m", "20m", "17m", "15m", "10m"};
  QHash<QString, Observed> none;
  auto best_of = [] (QList<BandScore> const& l) {
    BandScore b; for (auto const& s : l) if (s.score > b.score) b = s; return b.band; };
  auto at_noon = score_bands (bands, "FM14bg", noon, quiet, none);
  auto at_night = score_bands (bands, "FM14bg", night, quiet, none);
  QString bn = best_of (at_noon), bm = best_of (at_night);
  CHECK (bn == "20m" || bn == "17m" || bn == "15m");
  CHECK (bm == "80m" || bm == "40m");

  // Higher bands need flux.
  Solar low = quiet; low.sfi = 70;
  Solar high = quiet; high.sfi = 200;
  int month = 12;
  double e = sun_elevation_deg (lat, lon, noon);
  CHECK (predicted_openness ("10m", e, month, lat, high) > predicted_openness ("10m", e, month, lat, low) + 0.3);
  // A storm hurts 15 m more than 40 m.
  Solar storm = quiet; storm.kp = 7;
  double d15 = predicted_openness ("15m", e, month, lat, quiet) - predicted_openness ("15m", e, month, lat, storm);
  double d40 = predicted_openness ("40m", e, month, lat, quiet) - predicted_openness ("40m", e, month, lat, storm);
  CHECK (d15 > d40);
  CHECK (predicted_openness ("2m", e, month, lat, quiet) == 0.);

  // A band found dead an hour and a half ago at night is not retried on the
  // strength of its all-day prediction (2026-12-13: 40 -> 30 m twice, dead both times).
  {
    QHash<QString, Observed> nobs;
    qint64 t = night.toMSecsSinceEpoch ();
    Observed d30; d30.avg_decodes = 0.2; d30.cycles = 20; d30.last_ms = t - 105 * 60000;
    Observed w40; w40.avg_decodes = 4.4; w40.cycles = 40; w40.last_ms = t - 60000;
    nobs.insert ("30m", d30); nobs.insert ("40m", w40);
    auto ns = score_bands ({"40m", "30m"}, "FM14bg", night, quiet, nobs);
    CHECK (ns.value (1).score < ns.value (0).score);
    CHECK (ns.value (1).score < 0.4);
  }
  // Around sunrise a dead reading is held for 45 min only, so 20 m can be
  // retried as it opens (2026-12-13: dead at 11:59Z, sunrise 12:10Z).
  {
    QDateTime morning = QDateTime::fromString ("2026-12-13T12:50:00Z", Qt::ISODate);
    qint64 t = morning.toMSecsSinceEpoch ();
    QHash<QString, Observed> mobs;
    Observed d20; d20.avg_decodes = 0.2; d20.cycles = 20; d20.last_ms = t - 50 * 60000;
    mobs.insert ("20m", d20);
    double held = 0.3 * predicted_openness ("20m", sun_elevation_deg (lat, lon, morning), 12, lat, quiet);
    auto ms = score_bands ({"20m"}, "FM14bg", morning, quiet, mobs);
    CHECK (ms.value (0).score > held + 0.05);   // weighted 0.4, not 0.7
  }

  // Observed decodes override the model: a busy 40 m at noon beats a dead 20 m.
  QHash<QString, Observed> obs;
  qint64 now = noon.toMSecsSinceEpoch ();
  Observed o20; o20.avg_decodes = 0.5; o20.cycles = 20; o20.last_ms = now - 60000;
  Observed o40; o40.avg_decodes = 30; o40.cycles = 20; o40.last_ms = now - 5 * 60000;
  obs.insert ("20m", o20); obs.insert ("40m", o40);
  auto mixed = score_bands (bands, "FM14bg", noon, quiet, obs);
  double s20 = 0, s40 = 0;
  for (auto const& s : mixed) { if (s.band == "20m") s20 = s.score; if (s.band == "40m") s40 = s.score; }
  CHECK (s40 > s20);
  // Stale observations are ignored.
  Observed stale = o40; stale.last_ms = now - 3 * 3600 * 1000;
  CHECK (observed_activity (stale, now) < 0.);
  Observed few = o40; few.cycles = 2;
  CHECK (observed_activity (few, now) < 0.);

  // Hop decisions.
  HopPolicy pol;
  QList<BandScore> sc;
  BandScore a; a.band = "20m"; a.score = 0.4; sc << a;
  BandScore b; b.band = "40m"; b.score = 0.8; sc << b;
  Observed busy_here; busy_here.cycles = 20; busy_here.avg_decodes = 12;
  Observed dead_here; dead_here.cycles = 20; dead_here.avg_decodes = 0.5;
  QString why;
  CHECK (decide_hop ("20m", sc, 30, true, busy_here, pol, &why).isEmpty ());      // QSO in progress
  CHECK (decide_hop ("20m", sc, 5, false, busy_here, pol, &why).isEmpty ());      // min dwell
  CHECK (decide_hop ("20m", sc, 7, false, dead_here, pol, &why) == "40m");        // dead band leaves early
  CHECK (decide_hop ("20m", sc, 3, false, dead_here, pol, &why).isEmpty ());      // ...but not instantly
  CHECK (decide_hop ("20m", sc, 20, false, busy_here, pol, &why) == "40m");       // clearly better
  CHECK (decide_hop ("40m", sc, 20, false, busy_here, pol, &why).isEmpty ());     // already best
  sc[1].score = 0.5;
  CHECK (decide_hop ("20m", sc, 20, false, busy_here, pol, &why).isEmpty ());     // within margin
  CHECK (decide_hop ("20m", {}, 20, false, busy_here, pol, &why).isEmpty ());

  // A band measured recently as no busier than this one is not a target
  // (night of 2026-12-09: 40 m at 1.8/cycle left for 80 m last seen at 0.7).
  QList<BandScore> nsc;
  BandScore n40; n40.band = "40m"; n40.score = 0.36; n40.decodes = 1.8; nsc << n40;
  BandScore n80; n80.band = "80m"; n80.score = 0.88; n80.decodes = 0.7; nsc << n80;
  Observed weak40; weak40.cycles = 20; weak40.avg_decodes = 1.8;
  CHECK (decide_hop ("40m", nsc, 30, false, weak40, pol, &why).isEmpty ());     // 80 m was worse
  CHECK (why.contains ("80m"));
  nsc[1].decodes = 6.;
  CHECK (decide_hop ("40m", nsc, 30, false, weak40, pol, &why) == "80m");       // 80 m was busier
  nsc[1].decodes = -1.;
  CHECK (decide_hop ("40m", nsc, 30, false, weak40, pol, &why) == "80m");       // 80 m unmeasured

  // Heard bands are rated against this station's busiest recent band, so a
  // working 20 m at 5 decodes/cycle (5 W) is not abandoned for an unheard
  // band's daylight prediction (2026-12-11: left 20 m for dead 17/30/15 m).
  {
    QDateTime noon = QDateTime::fromString ("2026-12-11T17:00:00Z", Qt::ISODate);
    Solar sun; sun.valid = true; sun.sfi = 110.; sun.kp = 1.;
    QHash<QString, Observed> obs;
    Observed w20; w20.cycles = 20; w20.avg_decodes = 5.; w20.last_ms = noon.toMSecsSinceEpoch () - 60000;
    obs.insert ("20m", w20);
    auto s = score_bands ({"20m", "17m", "15m"}, "FM18", noon, sun, obs);
    double s20 = -1, best_other = -1;
    for (auto const& b : s) {
      if (b.band == "20m") { s20 = b.score; CHECK (b.decodes == 5.); }
      else best_other = qMax (best_other, b.score);
    }
    CHECK (s20 > best_other);
    CHECK (decide_hop ("20m", s, 20, false, w20, pol, &why).isEmpty ());
    // A dead band stays dead when it is the only one measured.
    Observed d17; d17.cycles = 20; d17.avg_decodes = 1.5; d17.last_ms = w20.last_ms;
    QHash<QString, Observed> only17; only17.insert ("17m", d17);
    auto s2 = score_bands ({"17m"}, "FM18", noon, sun, only17);
    CHECK (s2.value (0).observed < 0.25);
  }

  // Answer rate: our calls and the cycles with a message to us, decayed.
  {
    qint64 t0 = 1797000000000LL;
    Observed o;
    for (int i = 0; i < 10; ++i) note_call (o, t0);
    CHECK (answer_rate (o, t0) < 0.);                     // too few calls to say
    for (int i = 0; i < 40; ++i) note_call (o, t0);
    CHECK (o.unanswered == 50);
    for (int i = 0; i < 5; ++i) note_reply (o, t0);
    CHECK (o.unanswered == 0);
    CHECK (std::fabs (answer_rate (o, t0) - 0.1) < 1e-9);
    double c = 0.;
    CHECK (std::fabs (answer_rate (o, t0 + 3600000, &c) - 0.1) < 1e-9);  // rate kept...
    CHECK (std::fabs (c - 25.) < 1e-6);                                  // ...counts halved
    CHECK (answer_rate (o, t0 + 121 * 60000) < 0.);       // stale after two hours
  }

  // 2026-12-11 22Z-04Z: 40 m was busy (16 decodes/cycle) and never answered.
  {
    BandScore b40; b40.band = "40m"; b40.score = 0.68; b40.decodes = 16.; b40.answer = 0.;
    BandScore b30; b30.band = "30m"; b30.score = 0.50; b30.hist_qsos = 1.0;
    BandScore b20; b20.band = "20m"; b20.score = 0.45; b20.decodes = 1.;   // dead
    QList<BandScore> ev {b40, b30, b20};
    Observed here; here.cycles = 50; here.avg_decodes = 16.; here.unanswered = 95;
    CHECK (decide_hop ("40m", ev, 60, false, here, pol, &why) == "30m");  // deaf: leave, skip dead 20 m
    CHECK (why.contains ("does not answer"));
    Observed patient = here; patient.unanswered = 50;
    CHECK (decide_hop ("40m", ev, 60, false, patient, pol, &why).isEmpty ());  // not deaf yet
    CHECK (decide_hop ("40m", ev, 60, true, here, pol, &why).isEmpty ());      // never mid-QSO
    ev[1].answer = 0.; ev[1].decodes = 6.;                                     // 30 m deaf too
    CHECK (decide_hop ("40m", ev, 60, false, here, pol, &why).isEmpty ());
    CHECK (why.contains ("every other band"));
    // 12-15 16:56Z and 18:15Z: a busy 20 m that did not answer was left for
    // 30 m and 40 m with no QSOs at that hour, both quiet. Stay instead.
    {
      BandScore d20; d20.band = "20m"; d20.score = 0.6; d20.decodes = 8.; d20.answer = 0.01;
      BandScore q30; q30.band = "30m"; q30.score = 0.5; q30.hist_qsos = 0.4;
      BandScore q40; q40.band = "40m"; q40.score = 0.45;                     // no history
      Observed h20; h20.cycles = 100; h20.avg_decodes = 8.; h20.unanswered = 91;
      CHECK (decide_hop ("20m", {d20, q30, q40}, 60, false, h20, pol, &why).isEmpty ());
      CHECK (why.contains ("no other band has made QSOs"));
      q30.hist_qsos = 1.5;                                                   // a QSO band
      CHECK (decide_hop ("20m", {d20, q30, q40}, 60, false, h20, pol, &why) == "30m");
      q30.hist_qsos = -1.; q30.answer = 0.05; q30.decodes = 4.;              // answered lately
      CHECK (decide_hop ("20m", {d20, q30, q40}, 60, false, h20, pol, &why) == "30m");
    }
    // 12-16 07:38Z and 11:46Z: 30 m, usually dead at that hour, was tried
    // from a dead and from a deaf 40 m. A usually-open band is still fine.
    {
      BandScore f40; f40.band = "40m"; f40.score = 0.3; f40.decodes = 1.8;
      BandScore u30; u30.band = "30m"; u30.score = 0.5; u30.hist_decodes = 0.7; u30.hist_qsos = 0.3;
      Observed h40; h40.cycles = 50; h40.avg_decodes = 1.8;
      CHECK (decide_hop ("40m", {f40, u30}, 60, false, h40, pol, &why).isEmpty ());
      u30.hist_decodes = 1.5;                                                // still under 2: usually dead
      CHECK (decide_hop ("40m", {f40, u30}, 60, false, h40, pol, &why).isEmpty ());
      u30.hist_decodes = 4.0;                                                // usually open
      CHECK (decide_hop ("40m", {f40, u30}, 60, false, h40, pol, &why) == "30m");
      BandScore d40; d40.band = "40m"; d40.score = 0.6; d40.decodes = 5.; d40.answer = 0.01;
      Observed deaf40; deaf40.cycles = 100; deaf40.avg_decodes = 5.; deaf40.unanswered = 91;
      u30.hist_decodes = 1.3; u30.hist_qsos = 0.8;                           // a QSO once, but dead
      CHECK (decide_hop ("40m", {d40, u30}, 60, false, deaf40, pol, &why).isEmpty ());
      u30.decodes = 6.;                                                      // heard busy lately: the reading wins
      CHECK (decide_hop ("40m", {d40, u30}, 60, false, deaf40, pol, &why) == "30m");
    }
    // 2026-12-13 06:51Z: the only band left was 17 m, closed at night.
    BandScore b17; b17.band = "17m"; b17.score = 0.12; b17.hist_qsos = 1.0;
    QList<BandScore> night {b40, b17};
    CHECK (decide_hop ("40m", night, 60, false, here, pol, &why).isEmpty ());
    CHECK (why.contains ("no other band looks open"));

    // A band that answers is not left for a merely predicted one on a small
    // margin (2026-12-13 16:48Z: 20 m -> 17 m -> 30 m -> 20 m, 14 min lost).
    {
      BandScore w20; w20.band = "20m"; w20.score = 0.50; w20.decodes = 3.; w20.answer = 0.03;
      BandScore p17; p17.band = "17m"; p17.score = 0.65;
      Observed h20; h20.cycles = 100; h20.avg_decodes = 3.;
      CHECK (decide_hop ("20m", {w20, p17}, 60, false, h20, pol, &why).isEmpty ());
      p17.score = 0.85;
      CHECK (decide_hop ("20m", {w20, p17}, 60, false, h20, pol, &why) == "17m");   // clearly better
      w20.answer = 0.;                                                               // not answering
      p17.score = 0.65;
      CHECK (decide_hop ("20m", {w20, p17}, 60, false, h20, pol, &why) == "17m");
    }

    // From a dead band, a busy band is worth a try even if it did not answer.
    QList<BandScore> from30 {b40, b30};
    from30[1].decodes = 0.2;
    Observed dead30; dead30.cycles = 10; dead30.avg_decodes = 0.2;
    CHECK (decide_hop ("30m", from30, 7, false, dead30, pol, &why) == "40m");

    // 12-16/17 23:59Z-00:57Z: five hops between dead bands, each to one heard
    // a little less dead 9-40 min before. Stay; a band found dead over an
    // hour ago, or one heard open, is still worth a try.
    {
      BandScore n30; n30.band = "30m"; n30.score = 0.3; n30.decodes = 0.8; n30.age_min = 0.;
      BandScore n40; n40.band = "40m"; n40.score = 0.6; n40.decodes = 1.3; n40.age_min = 40.;
      BandScore n20; n20.band = "20m"; n20.score = 0.5; n20.decodes = 0.9; n20.age_min = 9.;
      Observed h30; h30.cycles = 20; h30.avg_decodes = 0.8;
      CHECK (decide_hop ("30m", {n30, n40, n20}, 10, false, h30, pol, &why).isEmpty ());
      CHECK (why.contains ("no better"));
      n40.age_min = 70.;                                                     // found dead long ago
      CHECK (decide_hop ("30m", {n30, n40, n20}, 10, false, h30, pol, &why) == "40m");
      n40.age_min = 20.; n40.decodes = 3.0;                                  // heard open lately
      CHECK (decide_hop ("30m", {n30, n40, n20}, 10, false, h30, pol, &why) == "40m");
    }
    // 12-17 12:18-12:46Z: from a dead band, high bands on the prediction
    // alone just after sunrise, then no way back to a clearly busier 40 m.
    {
      BandScore z30; z30.band = "30m"; z30.score = 0.2; z30.decodes = 0.0; z30.age_min = 0.;
      BandScore r40; r40.band = "40m"; r40.score = 0.4; r40.decodes = 1.5; r40.age_min = 17.;
      BandScore u20; u20.band = "20m"; u20.score = 0.5; u20.hist_decodes = 1.0;   // usually dead now
      BandScore p15; p15.band = "15m"; p15.score = 0.13;
      BandScore p10; p10.band = "10m"; p10.score = 0.03;
      Observed h30; h30.cycles = 30; h30.avg_decodes = 0.0;
      CHECK (decide_hop ("30m", {z30, r40, u20, p15, p10}, 17, false, h30, pol, &why) == "40m");
      h30.avg_decodes = 1.4; z30.decodes = 1.4;                                // 40 m barely busier
      CHECK (decide_hop ("30m", {z30, r40, u20, p15, p10}, 17, false, h30, pol, &why).isEmpty ());
      CHECK (!why.contains ("-1"));
      p15.score = 0.41;                                                        // full daylight
      CHECK (decide_hop ("30m", {z30, r40, u20, p15, p10}, 17, false, h30, pol, &why) == "15m");
      p15.score = 0.13;
      QList<BandScore> only {z30, u20};
      CHECK (decide_hop ("30m", only, 17, false, h30, pol, &why).isEmpty ());
      CHECK (why.contains ("usually has only 1.0"));
      z30.score = 0.1; only = {z30, p15};                                     // the planner names it only when it outscores here
      CHECK (decide_hop ("30m", only, 17, false, h30, pol, &why).isEmpty ());
      CHECK (why.contains ("not likely open yet"));
    }
    // 12-17 20:48Z and 23:04Z: 20 m and 30 m left on one reading just under
    // 2 decodes/cycle, minutes after a QSO there. A band is dead only after
    // 6 min below the mark and 20 min without a QSO.
    {
      qint64 t0 = 1797000000000LL;                       // any fixed time
      BandScore c20; c20.band = "20m"; c20.score = 0.5; c20.decodes = 1.8; c20.age_min = 0.;
      BandScore c30; c30.band = "30m"; c30.score = 0.6; c30.hist_decodes = 6.0;
      Observed h20; h20.cycles = 200; h20.avg_decodes = 1.8; h20.last_ms = t0;
      h20.lively_ms = t0 - 2 * 60000;                    // above 2.0 two minutes ago
      CHECK (decide_hop ("20m", {c20, c30}, 30, false, h20, pol, &why).isEmpty ());
      h20.lively_ms = t0 - 7 * 60000;                    // low for 7 min...
      h20.qso_ms = t0 - 9 * 60000;                       // ...but a QSO 9 min ago
      CHECK (decide_hop ("20m", {c20, c30}, 30, false, h20, pol, &why).isEmpty ());
      h20.qso_ms = t0 - 37 * 60000;                      // last QSO 37 min ago
      CHECK (decide_hop ("20m", {c20, c30}, 30, false, h20, pol, &why) == "30m");
      CHECK (why.contains ("20m is dead"));
      h20.qso_ms = 0; h20.lively_ms = 0;                 // unknown: as before
      CHECK (decide_hop ("20m", {c20, c30}, 30, false, h20, pol, &why) == "30m");
    }
    // 12-18 21:54Z and 22:20Z: a busy 40 m and then 30 m left for a 20 m found
    // dead 19-25 min before, because 20 m had answered 5% of calls earlier.
    {
      qint64 t0 = 1797000000000LL;
      BandScore k40; k40.band = "40m"; k40.score = 0.28; k40.decodes = 4.0; k40.age_min = 0.; k40.answer = 0.01;
      BandScore k20; k20.band = "20m"; k20.score = 0.50; k20.decodes = 0.7; k20.age_min = 25.; k20.answer = 0.05;
      Observed h40; h40.cycles = 200; h40.avg_decodes = 4.0; h40.last_ms = t0; h40.lively_ms = t0;
      CHECK (decide_hop ("40m", {k40, k20}, 30, false, h40, pol, &why).isEmpty ());
      CHECK (why.contains ("20m was no better"));
      k20.age_min = 65.;                                 // dead over an hour ago: worth a recheck
      CHECK (decide_hop ("40m", {k40, k20}, 30, false, h40, pol, &why) == "20m");
      k20.age_min = 25.; k20.decodes = 1.9;              // ...or clearly busier than a quiet here
      h40.avg_decodes = 0.8; h40.lively_ms = t0 - 60000; // quiet, but not dead yet
      CHECK (decide_hop ("40m", {k40, k20}, 30, false, h40, pol, &why) == "20m");
      // 22:20Z: from 30 m (2.4 decodes/cycle, not dead) to a 20 m heard at
      // 0.8 19 min before.
      BandScore k30; k30.band = "30m"; k30.score = 0.25; k30.decodes = 2.4; k30.age_min = 0.;
      k20.decodes = 0.8; k20.age_min = 19.; k20.score = 0.41;
      Observed h30; h30.cycles = 100; h30.avg_decodes = 2.4; h30.last_ms = t0; h30.lively_ms = t0;
      CHECK (decide_hop ("30m", {k30, k20, k40}, 20, false, h30, pol, &why).isEmpty ());
    }
    // CQ bursts (operator present): after 30 calls with no reply, and once
    // per visit before the planner leaves a band.
    {
      qint64 t0 = 1797000000000LL, arrived = t0 - 40 * 60000;
      CqBurstPolicy cq;
      Observed o; o.unanswered = 29;
      CHECK (!cq_burst_due (o, t0, arrived, false, cq));          // not yet
      o.unanswered = 30;
      CHECK (cq_burst_due (o, t0, arrived, false, cq));           // 30 calls, no reply
      o.cq_burst_ms = t0 - 20 * 60000;
      CHECK (!cq_burst_due (o, t0, arrived, false, cq));          // one 20 min ago
      o.cq_burst_ms = t0 - 41 * 60000;
      CHECK (cq_burst_due (o, t0, arrived, false, cq));           // 10 min burst + 30 min gap over
      o.unanswered = 0; o.cq_burst_ms = 0;
      CHECK (cq_burst_due (o, t0, arrived, true, cq));            // before a hop: none this visit
      o.cq_burst_ms = t0 - 5 * 60000;
      CHECK (!cq_burst_due (o, t0, arrived, true, cq));           // already had one here
      o.cq_burst_ms = arrived - 60000;
      CHECK (cq_burst_due (o, t0, arrived, true, cq));            // that was on an earlier visit
    }
    // ATU retune: our receive against a typical nearby receiver.
    {
      RetunePolicy rp;
      CHECK (receive_low (8, 40, rp));         // 12-19 08:25: 8 against 32-73
      CHECK (!receive_low (38, 40, rp));       // after the retune
      CHECK (!receive_low (15, 35, rp));       // a bit under is not low
      CHECK (!receive_low (0, -1, rp));        // no nearby receivers: no verdict
      qint64 t0 = 1797000000000LL;
      QList<AwardSpotter::Report> reps;
      auto add = [&] (QString rx, QString grid, int senders, qint64 hz, qint64 when) {
        for (int i = 0; i < senders; ++i) {
          AwardSpotter::Report r; r.receiver = rx; r.receiver_grid = grid; r.sender = QString ("S%1").arg (i);
          r.hz = hz; r.when_ms = when; reps << r; reps << r;   // repeats count once
        }
      };
      add ("A1", "FM14ab", 30, 7075000, t0 - 60000);
      add ("A2", "FM14cd", 50, 7075500, t0 - 60000);
      add ("A3", "FM14ef", 40, 7074800, t0 - 60000);
      add ("ME", "FM14bg", 9, 7075000, t0 - 60000);          // our own reports are left out
      add ("A4", "FN31aa", 90, 7075000, t0 - 60000);         // too far away
      add ("A5", "FM14aa", 90, 14075000, t0 - 60000);        // another band
      add ("A6", "FM14aa", 3, 7075000, t0 - 60000);          // too few to be a real receiver
      add ("A7", "FM14aa", 90, 7075000, t0 - 30 * 60000);    // too old
      CHECK (AwardSpotter::nearby_heard_median (reps, "FM14bg", "40m", "me", t0 - 15 * 60000) == 40);
      CHECK (AwardSpotter::nearby_heard_median (reps, "FM14bg", "20m", "me", t0 - 15 * 60000) == -1);
      add ("B1", "FM05ab", 20, 7075000, t0 - 60000);         // a neighbor square counts
      CHECK (AwardSpotter::nearby_heard_median (reps, "FM14bg", "40m", "me", t0 - 15 * 60000) == 35);
      QStringList sq = AwardSpotter::squares_near ("FM14bg", 300.);
      CHECK (sq.contains ("FM05") && sq.contains ("FM15") && sq.contains ("FM04") && !sq.contains ("FM14") && !sq.contains ("FM18"));
    }

    // A quieter band that answers is not "worse" than a busy one that does not.
    BandScore q40 = b40; q40.score = 0.55; q40.answer = 0.02;
    BandScore q20; q20.band = "20m"; q20.score = 0.80; q20.decodes = 8.; q20.answer = 0.12;
    Observed busy40; busy40.cycles = 50; busy40.avg_decodes = 16.;
    CHECK (decide_hop ("40m", {q40, q20}, 30, false, busy40, pol, &why) == "20m");
    q20.answer = 0.;                                                           // ...but a deaf one is
    CHECK (decide_hop ("40m", {q40, q20}, 30, false, busy40, pol, &why).isEmpty ());
  }

  // Scores: equally busy bands rank by how often they answer.
  {
    QDateTime t = QDateTime::fromString ("2026-12-12T23:00:00Z", Qt::ISODate);
    qint64 now = t.toMSecsSinceEpoch ();
    Solar sun; sun.valid = true; sun.sfi = 110.; sun.kp = 1.;
    Observed answering; answering.cycles = 40; answering.avg_decodes = 12.; answering.last_ms = now - 60000;
    for (int i = 0; i < 50; ++i) note_call (answering, now - 60000);
    for (int i = 0; i < 6; ++i) note_reply (answering, now - 60000);
    Observed silent = answering; silent.replies = 0.;
    QHash<QString, Observed> a; a.insert ("40m", answering);
    QHash<QString, Observed> d; d.insert ("40m", silent);
    auto sa = score_bands ({"40m"}, "FM18", t, sun, a);
    auto sd = score_bands ({"40m"}, "FM18", t, sun, d);
    CHECK (sa.value (0).score > sd.value (0).score + 0.2);
    CHECK (sa.value (0).reason.contains ("% of calls answered"));
    CHECK (sd.value (0).answer == 0.);
  }

  // Per-hour history: 30 m always dead at 03Z on past nights loses to 40 m
  // even though the textbook calls it an all-day band (12-13/14: tried and
  // found dead every two hours).
  {
    Solar sun; sun.valid = true; sun.sfi = 110.; sun.kp = 1.;
    QDateTime n3 (QDate (2026, 12, 15), QTime (3, 10), Qt::UTC);
    History h;
    for (int day = 1; day <= 2; ++day) {
      QDateTime t = n3.addDays (-day);
      for (int i = 0; i < 60; ++i) {
        note_history (h, "30m", t.addSecs (i * 30), 0);
        note_history (h, "40m", t.addSecs (i * 30), 12);
      }
      note_history_qso (h, "40m", t);
    }
    double d = 0, q = 0, c = 0;
    CHECK (history_at (h, "30m", n3, d, q, &c));
    CHECK (d < 0.01 && c > 80.);
    CHECK (history_at (h, "40m", n3, d, q));
    CHECK (d > 11.9 && q > 0.5);
    CHECK (!history_at (h, "20m", n3, d, q));                 // nothing recorded
    CHECK (!history_at (h, "30m", n3.addSecs (6 * 3600), d, q));   // other hour
    auto plain = score_bands ({"30m", "40m"}, "FM14bg", n3, sun, {});
    auto learned = score_bands ({"30m", "40m"}, "FM14bg", n3, sun, {}, &h);
    CHECK (learned.value (0).score < plain.value (0).score - 0.2);
    CHECK (learned.value (0).score < learned.value (1).score);
    CHECK (learned.value (0).reason.contains ("usually 0.0 decodes/cycle"));
    // A short failed try counts too: 12-15 03:09Z, 31 cycles of 20 m at 0.0
    // decodes were ignored and the planner left 40 m for it again.
    {
      History few;
      for (int i = 0; i < 16; ++i) note_history (few, "20m", n3.addDays (-1).addSecs (i * 30), 0);
      CHECK (history_at (few, "20m", n3, d, q, &c));
      auto p20 = score_bands ({"20m"}, "FM14bg", n3, sun, {});
      auto l20 = score_bands ({"20m"}, "FM14bg", n3, sun, {}, &few);
      CHECK (l20.value (0).score < p20.value (0).score - 0.05);
      History tiny;
      for (int i = 0; i < 4; ++i) note_history (tiny, "20m", n3.addSecs (-60 - i * 30), 0);
      CHECK (!history_at (tiny, "20m", n3, d, q));
    }
    // A band dead at this hour on past days scores near zero, so it cannot
    // pass the 0.3 needed to leave a deaf band (12-15 09:03Z, 40 -> 20 m).
    CHECK (learned.value (0).score < 0.15);
    // History nobody refreshes fades on reading too, so a band ruled out
    // at an hour is tried again weeks later.
    CHECK (history_at (h, "30m", n3.addDays (14), d, q, &c) && c < 0.3 * 120.);
    CHECK (!history_at (h, "30m", n3.addDays (42), d, q));
    // One QSO in a short visit does not make a 3 QSOs/h band.
    {
      History lucky;
      for (int i = 0; i < 19; ++i) note_history (lucky, "30m", n3.addDays (-1).addSecs (i * 30), 1);
      note_history_qso (lucky, "30m", n3.addDays (-1));
      CHECK (history_at (lucky, "30m", n3, d, q));
      CHECK (q < 1.);
    }
    // Old history fades: a week later it counts half.
    History aged = h;
    note_history (aged, "30m", n3.addDays (7), 0);
    CHECK (aged.value (history_key ("30m", 3)).cycles < 0.6 * h.value (history_key ("30m", 3)).cycles + 1.5);
  }

  // NOAA parsers (formats as served in December 2026, plus the older Kp array form).
  double sfi = 0, kp = -1;
  CHECK (parse_f107 (R"([{"time_tag":"2026-12-08T17:00:00","frequency":2800,"flux":121.0},
                         {"time_tag":"2026-12-07T22:00:00","frequency":2800,"flux":125.0}])", sfi));
  CHECK (std::fabs (sfi - 121.) < 0.01);
  CHECK (parse_kp (R"([{"time_tag":"2026-12-08T12:00:00","Kp":1.67},{"time_tag":"2026-12-08T15:00:00","Kp":2.33}])", kp));
  CHECK (std::fabs (kp - 2.33) < 0.01);
  CHECK (parse_kp (R"([["time_tag","Kp","a_running","station_count"],["2026-12-08 12:00:00.000","3.00","15","8"]])", kp));
  CHECK (std::fabs (kp - 3.) < 0.01);
  CHECK (!parse_f107 ("not json", sfi));
  CHECK (!parse_kp ("[]", kp));
}

static void test_award_needs ()
{
  AwardNeeds n;
  CHECK (!n.load ("not json"));
  CHECK (n.load (R"({"updated":"2026-12-11T14:00:00Z",
    "needed_entities":[{"entity":"Alaska","award":"WAS"},{"entity":"Hawaii","award":"WAS"}],
    "contests":[{"name":"ARRL RTTY Roundup","start":"2027-01-02T18:00:00Z","end":"2027-01-04T00:00:00Z"},
                {"name":"bad","start":"2027-01-05T00:00:00Z","end":"2027-01-04T00:00:00Z"}]})"));
  CHECK (n.need_count () == 2);
  CHECK (n.need_reason ("NA,Alaska,1,1") == "WAS: Alaska");
  CHECK (n.need_reason ("OC,Hawaii,31,61") == "WAS: Hawaii");
  CHECK (n.need_reason ("NA,United States,5,8").isEmpty ());
  CHECK (n.contests ().size () == 1);   // end before start is dropped
  qint64 during = QDateTime::fromString ("2027-01-03T12:00:00Z", Qt::ISODate).toMSecsSinceEpoch ();
  qint64 after = QDateTime::fromString ("2027-01-04T00:00:00Z", Qt::ISODate).toMSecsSinceEpoch ();
  CHECK (n.active_contest (during).name == "ARRL RTTY Roundup");
  CHECK (n.active_contest (after).name.isEmpty ());
  CHECK (!n.load ("[1,2]"));            // a bad file keeps what was loaded
  CHECK (n.need_count () == 2);

  CHECK (AwardNeeds::cq_tag ("CQ POTA K1ABC FN42") == "POTA");
  CHECK (AwardNeeds::cq_tag ("CQ K1ABC FN42").isEmpty ());
  CHECK (AwardNeeds::cq_tag ("CQ RU W9XYZ EN52") == "RU");
  CHECK (AwardNeeds::cq_tag ("CQ 145 K1ABC FN42").isEmpty ());
  CHECK (AwardNeeds::cq_tag ("K1ABC W9XYZ -10").isEmpty ());
  CHECK (AwardNeeds::is_pota_tag ("POTA"));
  CHECK (AwardNeeds::is_contest_tag ("TEST") && AwardNeeds::is_contest_tag ("RU"));
  CHECK (!AwardNeeds::is_contest_tag ("DX") && !AwardNeeds::is_contest_tag ("POTA"));

  // An award entity outranks a new DXCC under every goal and gets extra tries.
  Features award; award.award_need = "WAS: Alaska"; award.region_hears_us = -1;
  Features dxcc; dxcc.new_dxcc = true;
  for (int g = 0; g < PassiveGoal::kGoalCount; ++g) {
    CHECK (PassiveGoal::score (Goal (g), award) > PassiveGoal::score (Goal (g), dxcc));
    CHECK (PassiveGoal::is_goal_target (Goal (g), award));
  }
  CHECK (PassiveGoal::retry_budget (Goal::MaxQsoRate, award, 6) == 12);
  Features pota; pota.pota = true;
  Features plain;
  CHECK (PassiveGoal::score (Goal::Balanced, pota) == PassiveGoal::score (Goal::Balanced, plain) + 25);
  CHECK (PassiveGoal::explain (Goal::Balanced, award).contains ("needed for WAS: Alaska"));
}

static void test_award_targets ()
{
  // Every kind of target the needs file can name.
  AwardNeeds n;
  CHECK (n.load (R"({"needed_entities":[{"entity":"Hawaii","award":"WAS","grids":["BL","BK"],
                                         "countries":["United States","Hawaii"]}],
                     "needed_calls":[{"call":"vp8xx","award":"DXCC"}],
                     "needed_grids":[{"grid":"FN31","award":"VUCC"}]})"));
  CHECK (n.need_count () == 3);
  CHECK (n.need_for_station ("OC,Hawaii,31,61", "KH6ABC", "") == "WAS: Hawaii");       // by entity
  CHECK (n.need_for_station ("NA,United States,5,8", "W1ABC", "BL11") == "WAS: Hawaii"); // mainland call in Hawaii
  CHECK (n.need_for_station ("AS,Asiatic Russia,19,26", "UA0ABC", "BL11").isEmpty ());  // not a US call
  CHECK (n.need_for_station ("NA,United States,5,8", "W1ABC", "FN42").isEmpty ());
  CHECK (n.need_for_station ("NA,United States,5,8", "W1ABC", "FN31pr") == "VUCC: FN31"); // by grid
  CHECK (n.need_for_station ("SA,Falkland Islands,13,16", "VP8XX", "") == "DXCC: VP8XX"); // by call
  CHECK (n.spot_fields () == QStringList ({"BK", "BL", "FN"}));
  CHECK (n.spot_calls () == QStringList ({"VP8XX"}));
  // Files from before grids and calls existed still load.
  AwardNeeds old;
  CHECK (old.load (R"({"needed_entities":[{"entity":"Alaska","award":"WAS"}]})"));
  CHECK (old.need_reason ("NA,Alaska,1,1") == "WAS: Alaska");
  CHECK (old.spot_fields ().isEmpty ());
}

static void test_award_spotter ()
{
  using namespace AwardSpotter;
  CHECK (band_for_hz (14075000) == "20m");
  CHECK (band_for_hz (7074000) == "40m");
  CHECK (band_for_hz (10136000) == "30m");
  CHECK (band_for_hz (5000).isEmpty ());
  CHECK (distance_km ("FM14", "FM14") < 1.);
  CHECK (distance_km ("FM14", "BL11") > 7000.);
  CHECK (distance_km ("FM14", "xx") < 0.);

  qint64 t = 1797131000;   // seconds
  QByteArray xml = QString (R"(<?xml version="1.0"?><receptionReports>
    <receptionReport receiverCallsign="K4XYZ" receiverLocator="FM17ab" senderCallsign="WH6ABC" senderLocator="BL11ci" frequency="14075123" flowStartSeconds="%1" mode="FT8" sNR="-12" />
    <receptionReport receiverCallsign="JA1ZZZ" receiverLocator="PM95" senderCallsign="WH6ABC" senderLocator="BL11ci" frequency="21075000" flowStartSeconds="%1" mode="FT8" sNR="-3" />
    <receptionReport receiverCallsign="K4XYZ" receiverLocator="FM17ab" senderCallsign="K1ABC" senderLocator="FN42" frequency="7075000" flowStartSeconds="%1" mode="FT8" sNR="-5" />
    <receptionReport receiverCallsign="K4XYZ" receiverLocator="FM17ab" senderCallsign="WH6DEF" senderLocator="BL01" flowStartSeconds="%1" mode="FT8" sNR="-9" />
  </receptionReports>)").arg (t).toUtf8 ();
  auto reps = parse_reports (xml);
  CHECK (reps.size () == 3);                                 // the one without a frequency is dropped
  NeedFn hawaii = [] (QString const&, QString const& grid) {
    return grid.startsWith ("BL") ? QString ("WAS: Hawaii") : QString ();
  };
  qint64 now = (t + 60) * 1000;
  auto spots = find_spots (reps, "FM14", hawaii, 1500., now);
  CHECK (spots.size () == 1);                                // Japan is too far, K1ABC not needed
  CHECK (spots.value (0).band == "20m" && spots.value (0).receiver == "K4XYZ" && spots.value (0).snr == -12);
  CHECK (find_spots (reps, "FM14", hawaii, 1500., (t + 21 * 60) * 1000).isEmpty ());   // too old

  Spot a; a.call = "WH6A"; a.band = "20m"; a.snr = -20; a.when_ms = now;
  Spot b = a; b.call = "KL7B";
  Spot c = a; c.call = "WH6C"; c.band = "15m"; c.snr = -2;
  CHECK (best ({a, b, c}).band == "20m");                    // more needed stations beats one loud one
  CHECK (best ({}).band.isEmpty ());
  Spot stale = c; stale.when_ms = now - 25 * 60 * 1000;
  auto m = merge ({stale}, {a}, now);
  CHECK (m.size () == 1 && m.value (0).call == "WH6A");

  int cur = 0;
  CHECK (next_query ("FM14bg", {"BL"}, {"VP8XX"}, "FT8", cur).startsWith ("callsign=FM14&modify=grid&flowStartSeconds=-900&rronly=1&mode=FT8"));
  CHECK (next_query ("FM14bg", {"BL"}, {"VP8XX"}, "FT8", cur).startsWith ("callsign=BL&modify=grid"));
  CHECK (next_query ("FM14bg", {"BL"}, {"VP8XX"}, "FT8", cur).startsWith ("callsign=FM14"));
  CHECK (next_query ("FM14bg", {"BL"}, {"VP8XX"}, "FT8", cur).startsWith ("senderCallsign=VP8XX&"));
  int c2 = 1;
  CHECK (next_query ("FM14", {}, {}, "FT4", c2).startsWith ("callsign=FM14&modify=grid") );   // nothing else to ask
}

static void test_quiet_freq ()
{
  using namespace QuietFreq;
  CHECK (gap_at ({}, 1000) == kCap);
  CHECK (gap_at ({1000}, 1100) == 50);
  CHECK (gap_at ({1000}, 1020) == -30);              // overlapping
  qint64 now = 10000000;
  auto at = [now] (int hz, bool first, int ago_s = 30) { Heard h; h.hz = hz; h.first = first; h.ms = now - ago_s * 1000LL; return h; };

  // Busy everywhere but 1600-1900 Hz in our (first) period.
  QList<Heard> heard;
  for (int hz = 300; hz <= 2450; hz += 100) if (hz < 1600 || hz > 1900) heard << at (hz, true);
  Pick p = pick (heard, true, now, 1003);
  CHECK (p.hz >= 1700 && p.hz <= 1800);              // middle of the gap
  CHECK (!p.kept && p.gap >= 100);

  // Signals in the other period do not collide with us.
  QList<Heard> other;
  for (int i = 0; i < 5; ++i) other << at (1000 + i, false);
  for (int hz = 300; hz <= 2400; hz += 100) if (hz < 800 || hz > 1200) other << at (hz, true);
  p = pick (other, true, now, 1003);
  CHECK (p.kept && p.hz == 1003);

  // ...unless almost nothing was heard in ours: then everything counts.
  QList<Heard> sparse {at (1003, false), at (1010, false), at (2000, true)};
  p = pick (sparse, true, now, 1003);
  CHECK (!p.kept && gap_at ({1003, 1010, 2000}, p.hz) >= kClear);

  // The called station's frequency is avoided: callers pile onto it.
  p = pick ({}, true, now, 1822, {1822});
  CHECK (!p.kept && qAbs (p.hz - 1822) >= kWidth + kClear);
  CHECK (qAbs (p.hz - 1822) < 400);                  // but no farther than needed

  // Old signals are forgotten; the result stays inside the window.
  QList<Heard> old {at (1500, true, 600), at (1510, true, 600), at (1520, true, 600)};
  p = pick (old, true, now, 1500);
  CHECK (p.kept);
  // Between repeat calls: a neighbor 30 Hz away is tolerated, an overlap is not.
  QList<Heard> near {at (1030 + kWidth, true)};
  for (int hz = 1200; hz <= 2400; hz += 120) near << at (hz, true);
  CHECK (pick (near, true, now, 1000, {}, 300, 2500, 300000, 0).kept);
  CHECK (!pick (near, true, now, 1000).kept);         // a new call wants real space
  QList<Heard> onTop {at (1020, true)};
  for (int hz = 1200; hz <= 2400; hz += 120) onTop << at (hz, true);
  p = pick (onTop, true, now, 1000, {}, 300, 2500, 300000, 0);
  CHECK (!p.kept && p.gap >= kClear);
  p = pick ({}, true, now, 2490);
  CHECK (p.hz >= 300 && p.hz <= 2450);
}

int main ()
{
  test_privileges ();
  test_automatic_control ();
  test_goal_scoring ();
  test_retry_budget ();
  test_goal_keys ();
  test_station_tracker ();
  test_power_monitor ();
  test_band_planner ();
  test_award_needs ();
  test_award_targets ();
  test_award_spotter ();
  test_quiet_freq ();
  std::printf ("%d checks, %d failures\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
