#include "BandPlanner.h"

#include <cmath>
#include <QDate>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QtGlobal>

namespace BandPlanner
{
namespace
{
  double const kPi = 3.14159265358979323846;
  double deg2rad (double d) { return d * kPi / 180.; }
  double rad2deg (double r) { return r * 180. / kPi; }
  double clamp01 (double x) { return qBound (0., x, 1.); }

  // 0 at or below `lo`, 1 at or above `hi`, linear between.
  double ramp (double x, double lo, double hi)
  {
    if (hi <= lo) return x >= hi ? 1. : 0.;
    return clamp01 ((x - lo) / (hi - lo));
  }
}

bool grid_to_latlon (QString const& grid_in, double& lat, double& lon)
{
  QString g = grid_in.trimmed ().toUpper ();
  if (g.size () < 4) return false;
  QChar a = g[0], b = g[1], c = g[2], d = g[3];
  if (a < 'A' || a > 'R' || b < 'A' || b > 'R' || !c.isDigit () || !d.isDigit ()) return false;
  lon = (a.unicode () - 'A') * 20. - 180. + (c.unicode () - '0') * 2.;
  lat = (b.unicode () - 'A') * 10. - 90. + (d.unicode () - '0') * 1.;
  if (g.size () >= 6) {
    QChar e = g[4], f = g[5];
    if (e >= 'A' && e <= 'X' && f >= 'A' && f <= 'X') {
      lon += (e.unicode () - 'A') * (2. / 24.) + 1. / 24.;
      lat += (f.unicode () - 'A') * (1. / 24.) + 0.5 / 24.;
      return true;
    }
  }
  lon += 1.;   // center of the 4-character square
  lat += 0.5;
  return true;
}

double sun_elevation_deg (double lat, double lon, QDateTime const& utc_in)
{
  QDateTime utc = utc_in.toUTC ();
  int doy = utc.date ().dayOfYear ();
  double hour = utc.time ().hour () + utc.time ().minute () / 60. + utc.time ().second () / 3600.;
  // Approximate solar declination and equation of time (minutes).
  double gamma = 2. * kPi / 365. * (doy - 1 + (hour - 12.) / 24.);
  double decl = 0.006918 - 0.399912 * std::cos (gamma) + 0.070257 * std::sin (gamma)
    - 0.006758 * std::cos (2 * gamma) + 0.000907 * std::sin (2 * gamma)
    - 0.002697 * std::cos (3 * gamma) + 0.00148 * std::sin (3 * gamma);
  double eqtime = 229.18 * (0.000075 + 0.001868 * std::cos (gamma) - 0.032077 * std::sin (gamma)
                            - 0.014615 * std::cos (2 * gamma) - 0.040849 * std::sin (2 * gamma));
  double solar_min = hour * 60. + eqtime + 4. * lon;  // true solar time, minutes
  double ha = deg2rad (solar_min / 4. - 180.);
  double phi = deg2rad (lat);
  double s = std::sin (phi) * std::sin (decl) + std::cos (phi) * std::cos (decl) * std::cos (ha);
  return rad2deg (std::asin (qBound (-1., s, 1.)));
}

double predicted_openness (QString const& band, double elev, int month, double lat,
                           Solar const& solar_in, QString * why)
{
  // Without fresh solar data assume a middling cycle.
  Solar solar = solar_in;
  if (!solar.valid) { solar.sfi = 110.; solar.kp = 2.; }

  double day = ramp (elev, -6., 10.);        // 0 night .. 1 full day
  double night = 1. - ramp (elev, -12., 0.);  // 1 after nautical dusk
  double grey = (elev > -8. && elev < 6.) ? 1. : 0.;
  bool northern = lat >= 0.;
  bool summer = northern ? (month >= 5 && month <= 8) : (month >= 11 || month <= 2);
  bool winter = northern ? (month >= 11 || month <= 2) : (month >= 5 && month <= 8);

  double v = 0.;
  QString r;
  if (band == "160m") {
    v = 0.9 * night + 0.2 * grey;
    if (summer) v *= 0.6;  // static and short nights
    r = night > 0.5 ? "night band, dark now" : "night band, sun up";
  } else if (band == "80m") {
    v = 0.8 * night + 0.25 * grey + 0.1 * day;
    if (summer) v *= 0.75;
    r = night > 0.5 ? "night band, dark now" : "mostly local in daylight";
  } else if (band == "40m") {
    v = 0.9 * night + 0.35 * grey + 0.45 * day;
    r = night > 0.5 ? "good at night" : "regional by day";
  } else if (band == "30m") {
    v = 0.7 * night + 0.35 * grey + 0.6 * day;
    r = "all-day band";
  } else if (band == "20m") {
    double sfi_n = ramp (solar.sfi, 70., 150.);
    v = 0.9 * day + 0.3 * grey + night * (0.15 + 0.45 * sfi_n);
    r = day > 0.5 ? "daytime workhorse" : (sfi_n > 0.5 ? "open late on high flux" : "fading after dark");
  } else if (band == "17m") {
    v = day * (0.35 + 0.6 * ramp (solar.sfi, 80., 140.)) + night * 0.15 * ramp (solar.sfi, 150., 220.);
    r = day > 0.5 ? QString ("daylight, SFI %1").arg (qRound (solar.sfi)) : "needs daylight";
  } else if (band == "15m") {
    v = day * (0.2 + 0.75 * ramp (solar.sfi, 90., 160.)) + night * 0.1 * ramp (solar.sfi, 170., 240.);
    r = day > 0.5 ? QString ("daylight, SFI %1").arg (qRound (solar.sfi)) : "needs daylight";
  } else if (band == "12m") {
    v = day * (0.1 + 0.8 * ramp (solar.sfi, 100., 180.));
    r = day > 0.5 ? QString ("daylight, SFI %1").arg (qRound (solar.sfi)) : "needs daylight";
  } else if (band == "10m") {
    v = day * (0.1 + 0.85 * ramp (solar.sfi, 110., 190.));
    if (summer) v = qMax (v, 0.35 * day);  // sporadic E
    r = day > 0.5 ? QString ("daylight, SFI %1").arg (qRound (solar.sfi)) : "needs daylight";
  } else if (band == "6m") {
    v = day * (0.05 + 0.5 * ramp (solar.sfi, 160., 250.));
    if (summer) v = qMax (v, 0.45 * day);  // sporadic E season
    r = summer ? "sporadic E season" : "needs very high flux";
  } else {
    if (why) *why = "not modeled";
    return 0.;
  }
  if (winter && (band == "160m" || band == "80m" || band == "40m")) v *= 1.1;

  // Geomagnetic storms hurt the higher bands and polar paths first.
  if (solar.kp >= 4.) {
    double hit = ramp (solar.kp, 4., 7.);
    bool high = band == "20m" || band == "17m" || band == "15m" || band == "12m" || band == "10m";
    v *= 1. - (high ? 0.5 : 0.25) * hit;
    r += QString (", Kp %1").arg (solar.kp, 0, 'f', 1);
  }
  if (why) *why = r;
  return clamp01 (v);
}

namespace
{
  double const kCallHalfLifeMin = 60.;
  double const kMinCalls = 20.;      // fewer recent calls than this: rate unknown
  double const kGoodRate = 0.10;     // 1 reply cycle per 10 calls is a good band
  double const kDeafRate = 0.01;     // under 1 in 100 counts as not answering

  void decay_calls (Observed & o, qint64 now_ms)
  {
    if (o.calls_ms > 0 && now_ms > o.calls_ms) {
      double f = std::pow (0.5, (now_ms - o.calls_ms) / 60000. / kCallHalfLifeMin);
      o.calls *= f;
      o.replies *= f;
    }
    o.calls_ms = now_ms;
  }
}

void note_call (Observed & o, qint64 now_ms)
{
  decay_calls (o, now_ms);
  o.calls += 1.;
  ++o.unanswered;
}

void note_reply (Observed & o, qint64 now_ms)
{
  decay_calls (o, now_ms);
  o.replies += 1.;
  o.unanswered = 0;
}

double answer_rate (Observed const& o, qint64 now_ms, double * calls)
{
  if (o.calls_ms <= 0 || (now_ms - o.calls_ms) / 60000. > 120.) return -1.;
  Observed c = o;
  decay_calls (c, now_ms);
  if (calls) *calls = c.calls;
  if (c.calls < kMinCalls) return -1.;
  return clamp01 (c.replies / c.calls);
}

double observed_activity (Observed const& o, qint64 now_ms)
{
  if (o.cycles < 4 || o.last_ms <= 0) return -1.;
  double age_min = (now_ms - o.last_ms) / 60000.;
  if (age_min > 120.) return -1.;
  // 25+ decodes per FT8 cycle is a busy band.
  return clamp01 (o.avg_decodes / 25.);
}

QString history_key (QString const& band, int utc_hour)
{
  return band + "@" + QString::number (utc_hour);
}

namespace
{
  constexpr double kHistoryHalfLifeMs = 7. * 24. * 3600000.;
  // A failed try on a dead band lasts about 6 min and leaves only ~12 RX
  // cycles, so a few are enough to use; full weight comes at kHistoryFullCycles.
  // (12-15 03:09Z: 31 cycles of 20 m at 0.0 decodes were ignored under a
  // flat 40-cycle minimum and the planner hopped 40 -> 20 m again.)
  constexpr double kHistoryMinCycles = 8.;
  constexpr double kHistoryFullCycles = 40.;
  constexpr double kCyclesPerHour = 120.;     // RX cycles in an hour of passive mode

  HourStat & decayed (History & h, QString const& band, QDateTime const& utc)
  {
    qint64 now = utc.toMSecsSinceEpoch ();
    HourStat & s = h[history_key (band, utc.toUTC ().time ().hour ())];
    if (s.last_ms > 0 && now > s.last_ms) {
      double f = std::pow (0.5, (now - s.last_ms) / kHistoryHalfLifeMs);
      s.cycles *= f; s.decodes *= f; s.qsos *= f;
    }
    s.last_ms = now;
    return s;
  }
}

void note_history (History & h, QString const& band, QDateTime const& utc, int decodes)
{
  HourStat & s = decayed (h, band, utc);
  s.cycles += 1.;
  s.decodes += decodes;
}

void note_history_qso (History & h, QString const& band, QDateTime const& utc)
{
  decayed (h, band, utc).qsos += 1.;
}

bool history_at (History const& h, QString const& band, QDateTime const& utc,
                 double & decodes, double & qsos_per_hour, double * cycles)
{
  int hour = utc.toUTC ().time ().hour ();
  double c = 0., d = 0., q = 0.;
  for (int off = -1; off <= 1; ++off) {
    auto it = h.constFind (history_key (band, (hour + off + 24) % 24));
    if (it == h.constEnd ()) continue;
    double w = off == 0 ? 1. : 0.5;
    // Age what was not refreshed, so a band ruled out at an hour gets
    // tried again after a few weeks instead of staying ruled out forever.
    qint64 now = utc.toMSecsSinceEpoch ();
    if (it->last_ms > 0 && now > it->last_ms)
      w *= std::pow (0.5, (now - it->last_ms) / kHistoryHalfLifeMs);
    c += w * it->cycles; d += w * it->decodes; q += w * it->qsos;
  }
  if (cycles) *cycles = c;
  if (c < kHistoryMinCycles) return false;
  decodes = d / c;
  // One lucky QSO in a few minutes of listening is not a rate: add an hour
  // of quiet listening before dividing (12-15: one 30 m QSO in 19 cycles at
  // 11Z read as 3 QSOs/h and drew hops to a dead band at 06, 10 and 11Z).
  qsos_per_hour = q / (c + kCyclesPerHour) * kCyclesPerHour;
  return true;
}

QList<BandScore> score_bands (QList<QString> const& bands, QString const& grid,
                              QDateTime const& utc, Solar const& solar,
                              QHash<QString, Observed> const& observed,
                              History const* history)
{
  QList<BandScore> out;
  double lat = 0., lon = 0.;
  bool have_place = grid_to_latlon (grid, lat, lon);
  double elev = have_place ? sun_elevation_deg (lat, lon, utc) : 0.;
  int month = utc.toUTC ().date ().month ();
  qint64 now = utc.toMSecsSinceEpoch ();
  // Rate what we heard against the busiest band this station has heard
  // lately, not a fixed 25 decodes/cycle. A 5 W station hears ~5/cycle on
  // a working band, which on the fixed scale scored 0.2 and lost to any
  // unheard band's 0.6-0.9 prediction: on 2026-12-11 it left 20 m (where
  // it was making QSOs) for 17, 30 and 15 m, all dead. The floor keeps a
  // dead band dead when it is the only one measured.
  double ref = 8.;
  for (auto const& b : bands) {
    Observed o = observed.value (b);
    if (observed_activity (o, now) >= 0.) ref = qMax (ref, o.avg_decodes);
  }
  for (auto const& b : bands) {
    BandScore s;
    s.band = b;
    QString why;
    s.predicted = predicted_openness (b, elev, month, lat, solar, &why);
    // Past days at this hour correct the textbook prediction for this
    // station: on 12-13/14 the planner tried 20 m and 30 m at night every
    // two hours, finding both dead every time (23 of 49 hops undone).
    double hd = 0., hq = 0., hc = 0.;
    if (history && history_at (*history, b, utc, hd, hq, &hc)) {
      double hist = 0.6 * clamp01 (hd / ref) + 0.4 * clamp01 (hq / 2.);
      // A band that has been dead at this hour on past days stays dead
      // whatever the textbook says: at 09:03Z on 12-15 the planner left 40 m
      // for 20 m, which the history had at 0.0 decodes and 0.0 QSOs/h,
      // because the prediction still carried 40% of the score.
      double cap = (hd < 1. && hq < 0.1) ? 0.9 : 0.6;
      double hw = cap * qMin (1., hc / kHistoryFullCycles);
      s.predicted = (1. - hw) * s.predicted + hw * hist;
      s.hist_qsos = hq;
      s.hist_decodes = hd;
      why += QString ("; usually %1 decodes/cycle, %2 QSOs/h at this hour")
               .arg (hd, 0, 'f', 1).arg (hq, 0, 'f', 1);
    }
    Observed o = observed.value (b);
    s.observed = observed_activity (o, now);
    s.answer = answer_rate (o, now);
    if (s.observed >= 0.) {
      s.decodes = o.avg_decodes;
      s.age_min = (now - o.last_ms) / 60000.;
      s.observed = clamp01 (o.avg_decodes / ref);
      // Half of what we measured is how busy the band is, half is whether
      // anyone there answers us. Busy but deaf scores like half busy.
      if (s.answer >= 0.)
        s.observed = 0.5 * s.observed + 0.5 * clamp01 (s.answer / kGoodRate);
      // Fresh data wins more weight the newer it is. A band we found dead
      // stays trusted as dead for the full two hours: on 2026-12-13 the
      // planner went 40 -> 30 m at 01:56 and again at 03:47, finding 30 m
      // dead (0.1-0.2 decodes/cycle) both times, because the all-day
      // prediction outweighed a measurement over 30 min old.
      // From twilight on, bands open within the hour, so a dead reading
      // holds only 45 min: at 11:59Z on 12-13 20 m was dead just before
      // sunrise and would otherwise have been shut out until 14Z.
      double age_min = (now - o.last_ms) / 60000.;
      double dead_hold = elev > -12. ? 45. : 120.;
      double w = (age_min < 30. || (o.avg_decodes < 2. && age_min < dead_hold)) ? 0.7 : 0.4;
      s.score = (1. - w) * s.predicted + w * s.observed;
      s.reason = QString ("%1; heard %2 decodes/cycle %3 min ago")
        .arg (why).arg (o.avg_decodes, 0, 'f', 1).arg (qRound (age_min));
      if (s.answer >= 0.)
        s.reason += QString ("; %1% of calls answered").arg (100. * s.answer, 0, 'f', 0);
    } else {
      s.score = s.predicted;
      s.reason = why;
    }
    out << s;
  }
  return out;
}

bool receive_low (int ours, int nearby_median, RetunePolicy const& policy)
{
  return nearby_median > 0 && ours >= 0 && ours < policy.low_ratio * nearby_median;
}

bool cq_burst_due (Observed const& here, qint64 now_ms, qint64 arrived_ms,
                   bool before_hop, CqBurstPolicy const& policy)
{
  // Before leaving a band, one burst per visit.
  if (before_hop) return here.cq_burst_ms < arrived_ms;
  bool recent = here.cq_burst_ms > 0
      && now_ms - here.cq_burst_ms < qint64 (policy.burst_min + policy.gap_min) * 60000;
  return here.unanswered >= policy.after_calls && !recent;
}

QString decide_hop (QString const& current, QList<BandScore> const& scores,
                    double minutes_here, bool busy, Observed const& here,
                    HopPolicy const& policy, QString * why)
{
  auto say = [why] (QString const& s) { if (why) *why = s; };
  if (busy) { say ("QSO in progress"); return {}; }
  if (scores.isEmpty ()) { say ("no bands selected"); return {}; }

  bool measured_here = here.cycles >= 4;
  // The last cycle heard here stands in for the clock.
  qint64 now = here.last_ms;
  bool low_long = here.lively_ms <= 0
      || now - here.lively_ms >= qint64 (policy.dead_band_min) * 60000;
  bool qso_lately = here.qso_ms > 0 && now - here.qso_ms < qint64 (policy.dead_qso_min) * 60000;
  bool dead = measured_here && here.avg_decodes < policy.dead_decodes && low_long && !qso_lately;
  // Busy but nobody answers: on 2026-12-11 40 m held 16 decodes/cycle and
  // took about 650 calls without a single reply over six hours.
  bool deaf = !dead && here.unanswered >= policy.deaf_calls;
  BandScore const* cur = nullptr;
  for (auto const& s : scores) if (s.band == current) cur = &s;
  double here_rate = cur ? cur->answer : -1.;

  // A band we measured in the last two hours as worse than this one is not
  // worth a hop, whatever the time-of-day prediction says. Without this the
  // planner rotated between dead bands all night.
  auto known_worse = [&] (BandScore const& s) {
    if (s.band == current) return false;
    // Not heard lately: past days at this hour stand in for a reading. A
    // band usually dead at this hour is not worth a hop, nor, from a dead
    // band, one usually quieter than what we hear here now (12-16: 40 -> 30 m
    // at 07:38Z and 11:46Z, 30 m usually 0.7 and 1.3 decodes/cycle, both
    // dead on arrival and left 7-8 min later).
    if (s.decodes < 0. && s.hist_decodes >= 0.) {
      if (s.hist_decodes < policy.dead_decodes) return true;
      if (dead && s.hist_decodes <= here.avg_decodes) return true;
    }
    bool s_dead = s.decodes >= 0. && s.decodes < policy.dead_decodes;
    bool s_deaf = s.answer >= 0. && s.answer < kDeafRate;
    // From a dead band, anything busier is worth a try, deaf or not, but not
    // a band we found dead within the hour: 1.3 beats 0.8 decodes/cycle only
    // on paper.
    if (dead) {
      if (s_dead && s.age_min >= 0. && s.age_min < policy.dead_recheck_min
          && s.decodes < here.avg_decodes + policy.dead_recheck_gain) return true;
      if (s.decodes < 0. && s.hist_decodes < 0. && s.score < policy.dead_min_score) return true;
      return s.decodes >= 0. && s.decodes <= here.avg_decodes;
    }
    if (deaf) return s_dead || s_deaf;
    if (s_deaf) return true;
    // A band we found dead within the hour is not a target from a band that
    // is not dead, however well it answered before: on 12-18 at 21:54Z and
    // 22:20Z the planner left a busy 40 m and then 30 m for a 20 m heard at
    // 0.7-0.8 decodes/cycle 19-25 min before, on 20 m's 5% answer rate from
    // the afternoon. It went on to make no QSO there.
    if (s_dead && s.age_min >= 0. && s.age_min < policy.dead_recheck_min
        && s.decodes < here.avg_decodes + policy.dead_recheck_gain) return true;
    bool answers_better = s.answer >= 0. && here_rate >= 0. && s.answer > here_rate;
    return measured_here && s.decodes >= 0. && s.decodes <= here.avg_decodes && !answers_better;
  };
  BandScore const* best = nullptr;
  BandScore const* skipped = nullptr;
  BandScore const* unproven = nullptr;
  for (auto const& s : scores) {
    // A deaf band is not a choice while anything else is.
    if (deaf && s.band == current) continue;
    if (deaf && s.hist_qsos < policy.deaf_min_qsos && s.answer < policy.proven_rate) {
      if (!known_worse (s) && (!unproven || s.score > unproven->score)) unproven = &s;
      continue;
    }
    if (known_worse (s)) {
      if (!skipped || s.score > skipped->score) skipped = &s;
      continue;
    }
    if (!best || s.score > best->score) best = &s;
  }
  if (deaf && !best && unproven) {
    say (QString ("%1 does not answer, but no other band has made QSOs at this hour (best: %2, %3)")
         .arg (current).arg (unproven->band).arg (unproven->score, 0, 'f', 2));
    return {};
  }
  if (deaf && !best) {
    say (QString ("%1 does not answer, but every other band is dead or does not answer either").arg (current));
    return {};
  }
  if (deaf && best->score < policy.deaf_min_score) {
    say (QString ("%1 does not answer, but no other band looks open (best: %2, %3)")
         .arg (current).arg (best->band).arg (best->score, 0, 'f', 2));
    return {};
  }
  if (deaf) {
    say (QString ("%1 does not answer (%2 calls without a reply); %3 looks better: %4")
         .arg (current).arg (here.unanswered).arg (best->band).arg (best->reason));
    return best->band;
  }
  if (!best || best->band == current) {
    if (skipped && (!cur || skipped->score > cur->score)) {
      if (skipped->decodes >= 0.)
        say (QString ("%1 was no better (%2 decodes/cycle) when last heard")
             .arg (skipped->band).arg (skipped->decodes, 0, 'f', 1));
      else if (skipped->hist_decodes >= 0.)
        say (QString ("%1 usually has only %2 decodes/cycle at this hour")
             .arg (skipped->band).arg (skipped->hist_decodes, 0, 'f', 1));
      else
        say (QString ("%1 is not likely open yet (%2)")
             .arg (skipped->band).arg (skipped->score, 0, 'f', 2));
    } else
      say ("current band is the best choice");
    return {};
  }

  if (dead && minutes_here >= policy.dead_band_min) {
    say (QString ("%1 is dead (%2 decodes/cycle); %3 looks better: %4")
         .arg (current).arg (here.avg_decodes, 0, 'f', 1).arg (best->band).arg (best->reason));
    return best->band;
  }
  if (minutes_here < policy.min_dwell_min) {
    say (QString ("staying at least %1 min on %2").arg (policy.min_dwell_min).arg (current));
    return {};
  }
  double cur_score = cur ? cur->score : 0.;
  bool proven = measured_here && here_rate >= policy.proven_rate;
  bool unmeasured = best->decodes < 0.;
  double margin = (proven && unmeasured) ? policy.proven_margin : policy.switch_margin;
  if (best->score >= cur_score + margin) {
    say (QString ("%1 (%2) beats %3 (%4): %5")
         .arg (best->band).arg (best->score, 0, 'f', 2).arg (current)
         .arg (cur_score, 0, 'f', 2).arg (best->reason));
    return best->band;
  }
  say (QString ("%1 is close enough to the best (%2)").arg (current).arg (best->band));
  return {};
}

bool parse_f107 (QByteArray const& json, double& sfi)
{
  auto doc = QJsonDocument::fromJson (json);
  if (!doc.isArray ()) return false;
  // Newest entry first; pick the most recent by time_tag to be safe.
  QString best_tag;
  bool found = false;
  for (auto const& v : doc.array ()) {
    auto o = v.toObject ();
    double f = o.value ("flux").toDouble (-1.);
    QString tag = o.value ("time_tag").toString ();
    if (f > 0. && f < 1000. && (!found || tag > best_tag)) {
      sfi = f; best_tag = tag; found = true;
    }
  }
  return found;
}

bool parse_kp (QByteArray const& json, double& kp)
{
  auto doc = QJsonDocument::fromJson (json);
  if (!doc.isArray ()) return false;
  QString best_tag;
  bool found = false;
  for (auto const& v : doc.array ()) {
    double k = -1.;
    QString tag;
    if (v.isObject ()) {
      auto o = v.toObject ();
      k = o.value ("Kp").toDouble (-1.);
      tag = o.value ("time_tag").toString ();
    } else if (v.isArray ()) {
      // Older format: [["time_tag","Kp",...], ["2026-12-08 15:00:00","1.67",...]]
      auto a = v.toArray ();
      if (a.size () < 2) continue;
      bool ok = false;
      k = a.at (1).toString ().toDouble (&ok);
      if (!ok) continue;
      tag = a.at (0).toString ();
    }
    if (k >= 0. && k <= 9. && (!found || tag > best_tag)) {
      kp = k; best_tag = tag; found = true;
    }
  }
  return found;
}
}
