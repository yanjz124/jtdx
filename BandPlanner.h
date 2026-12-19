// Picks the HF/6 m band most likely to be productive right now for FT8/FT4
// style operation, and decides when an automatic band switch is worth it.
//
// Inputs:
//   * Sun elevation at the station (from grid, date and UTC time), which
//     drives day/night/greyline behavior of each band.
//   * Solar flux (10.7 cm SFI) and planetary Kp from NOAA SWPC.
//   * What JTDX actually decoded on each band on recent visits.
//   * How often stations answered our calls there. A band can be full of
//     strong signals and still never answer a 5 W station (40 m in the
//     evening: about 650 calls and no reply from 22 to 04Z on 2026-12-11).
//
// Pure logic with no GUI or network dependency so it can be unit tested.
// The prediction is a rule-of-thumb model, not a propagation engine; the
// observed decode rates correct it as the session goes on.

#ifndef BAND_PLANNER_H
#define BAND_PLANNER_H

#include <QByteArray>
#include <QDateTime>
#include <QHash>
#include <QList>
#include <QString>

namespace BandPlanner
{
  struct Solar {
    bool valid = false;
    double sfi = 0.;      // 10.7 cm solar flux units
    double kp = 0.;       // planetary K index, 0..9
    qint64 fetched_ms = 0;
  };

  // What the station heard on one band.
  struct Observed {
    double avg_decodes = 0.;  // moving average of decodes per RX cycle
    int cycles = 0;           // RX cycles observed (lifetime this session)
    int qsos = 0;             // QSOs logged on this band this session
    qint64 last_ms = 0;       // last time a cycle was observed here
    // Our calls and the RX cycles with a message to us, both decayed with a
    // one hour half-life so the answer rate follows the band as it changes.
    double calls = 0.;
    double replies = 0.;
    qint64 calls_ms = 0;      // when calls/replies were last updated
    int unanswered = 0;       // calls in a row with no reply since arriving here
    // Last cycle with avg_decodes at or above the dead mark (2 decodes/cycle),
    // or the arrival on this band; 0 if unknown. A band is dead only once it
    // has stayed below the mark since then for dead_band_min.
    qint64 lively_ms = 0;
    qint64 qso_ms = 0;        // last QSO logged on this band, 0 if none
    qint64 cq_burst_ms = 0;   // last CQ burst started on this band, 0 if none
  };

  // Record one of our transmissions, or an RX cycle in which someone sent
  // us a message, on the band `o` describes.
  void note_call (Observed & o, qint64 now_ms);
  void note_reply (Observed & o, qint64 now_ms);

  // Fraction of our calls answered here, or -1 when there are too few
  // recent calls to say. `calls` receives the decayed call count.
  double answer_rate (Observed const& o, qint64 now_ms, double * calls = nullptr);

  // What this station heard on one band at one UTC hour, over past days.
  // Sums decay with a one week half-life so the history follows the season.
  struct HourStat {
    double cycles = 0.;     // RX cycles observed
    double decodes = 0.;    // decodes summed over those cycles
    double qsos = 0.;       // QSOs logged
    qint64 last_ms = 0;     // when the sums were last decayed
  };
  // Keyed by history_key (band, hour).
  using History = QHash<QString, HourStat>;
  QString history_key (QString const& band, int utc_hour);
  void note_history (History & h, QString const& band, QDateTime const& utc, int decodes);
  void note_history_qso (History & h, QString const& band, QDateTime const& utc);
  // What this hour usually looks like on `band`, from the hour itself and
  // half-weighted neighbors. False when there are too few cycles to say.
  bool history_at (History const& h, QString const& band, QDateTime const& utc,
                   double & decodes, double & qsos_per_hour, double * cycles = nullptr);

  struct BandScore {
    QString band;
    double predicted = 0.;  // 0..1 from sun/solar model, corrected by history
    double observed = -1.;  // 0..1 from recent decodes, -1 if no fresh data
    double decodes = -1.;   // average decodes/cycle behind "observed", -1 if none
    double age_min = -1.;   // minutes since `decodes` was measured, -1 if none
    double answer = -1.;    // fraction of our calls answered here, -1 if unknown
    double hist_qsos = -1.; // QSOs/h this station usually makes here at this hour, -1 if unknown
    double hist_decodes = -1.; // decodes/cycle usually heard here at this hour, -1 if unknown
    double score = 0.;      // blended 0..1
    QString reason;
  };

  // Maidenhead grid (4 or 6 characters) to latitude/longitude in degrees.
  // Returns false for an invalid grid.
  bool grid_to_latlon (QString const& grid, double& lat, double& lon);

  // Sun elevation in degrees at the given place and UTC time.
  double sun_elevation_deg (double lat, double lon, QDateTime const& utc);

  // Model-only openness of a band, 0..1. `band` is a JTDX band name
  // such as "20m". Unknown bands return 0.
  double predicted_openness (QString const& band, double sun_elev_deg, int month,
                             double lat, Solar const& solar, QString * why = nullptr);

  // Observed activity, 0..1, or -1 when the data is missing or stale.
  double observed_activity (Observed const& o, qint64 now_ms);

  // Scores every band in `bands`.
  QList<BandScore> score_bands (QList<QString> const& bands, QString const& grid,
                                QDateTime const& utc, Solar const& solar,
                                QHash<QString, Observed> const& observed,
                                History const* history = nullptr);

  struct HopPolicy {
    int min_dwell_min = 15;        // stay at least this long on a band
    int dead_band_min = 6;         // ...unless it is dead for this long
    double dead_decodes = 2.;      // "dead" = fewer decodes per cycle than this
    double switch_margin = 0.15;   // best must beat current by this much
    // A band that answers us is not left for one we only predict unless the
    // prediction wins by this much (2026-12-13 16:48Z: 20 m, 3% answered,
    // left for 17 m on a 0.15 margin; 17 m and then 30 m were dead).
    double proven_margin = 0.30;
    double proven_rate = 0.02;     // answer rate that makes a band "proven"
    int deaf_calls = 90;
    // Leave a band that does not answer only for one that may be open: on
    // 2026-12-13 at 06:51Z the planner left 40 m for 17 m, closed at night.
    double deaf_min_score = 0.3;           // this many calls in a row with no reply
                                   // (about 45 min) make a band "deaf"
    // A busy band that does not answer is still left only for a band with a
    // record of QSOs: one this station usually makes QSOs on at this hour,
    // or one that answered us lately. On 12-15 at 16:56Z and 18:15Z the
    // planner left a busy 20 m for 30 m and 40 m, found both quiet, and came
    // back 15 and 7 min later; staying on 20 m made QSOs at 17:20 and 18:57.
    double deaf_min_qsos = 0.5;            // QSOs/h at this hour, from history
    // From a dead band, a band we found dead this recently is no better, even
    // if it was a little less dead. On 12-16/17 between 23:59Z and 00:57Z the
    // planner hopped 30 -> 40 -> 30 -> 20 -> 30 -> 40 m, each time to a band
    // heard at 0.8-1.6 decodes/cycle 9-40 min before, with no QSO on any.
    int dead_recheck_min = 60;
    // ...unless it was clearly busier than here: on 12-17 at 12:46Z the rule
    // kept the planner on a 10 m with no decodes at all rather than go back
    // to a 40 m heard at 1.5 decodes/cycle 45 min before.
    double dead_recheck_gain = 1.;         // decodes/cycle over here's
    // From a dead band, a band never heard and with no history at this hour
    // goes on the prediction alone, and only when the prediction says it is
    // likely open. On 12-17 at 12:18-12:32Z, just after sunrise, the planner
    // went 30 -> 15 -> 12 -> 10 m on predictions of 0.13, 0.06 and 0.03.
    double dead_min_score = 0.3;
    // A band is dead only when its average has stayed below dead_decodes for
    // dead_band_min, and it has made no QSO in the last dead_qso_min. On 12-17
    // the planner left 20 m at 18:04Z, 20:48Z and 22:12Z and 30 m at 23:04Z on
    // a single reading of 1.7-2.0 decodes/cycle, 1-14 min after a QSO there;
    // the band it went to made none, and it came back 14-20 min later.
    int dead_qso_min = 20;
  };

  // CQ bursts: with an operator present (local control), a band where
  // nobody has answered for a while gets a spell of CQ before the planner
  // gives up on it. An unattended station may not call CQ outside the
  // 97.221(b) segments, so this never runs without an operator.
  struct CqBurstPolicy {
    int after_calls = 30;   // calls in a row with no reply (about 15 min)
    int burst_min = 10;     // how long to call CQ
    int gap_min = 30;       // quiet time after a burst before another
  };

  // True when a CQ burst should start now on the band `here` describes.
  //   arrived_ms  - when we arrived on this band
  //   before_hop  - the planner wants to leave this band
  bool cq_burst_due (Observed const& here, qint64 now_ms, qint64 arrived_ms,
                     bool before_hop, CqBurstPolicy const& policy);

  // ATU retune: the KX2's match on 40 m drifts over a few hours (12-17 to
  // 12-19: 40 m receive fell to a fifth of what nearby stations heard four
  // times, and a retune brought it back each time). Receive is "low" when we
  // hear under low_ratio of what a typical nearby receiver hears.
  struct RetunePolicy {
    double low_ratio = 0.4;
    int low_polls = 3;      // checks in a row (one per PSK Reporter poll, 5-7 min apart)
    int window_min = 15;    // what both counts cover
    int gap_min = 60;       // at most one retune per band per hour
  };
  bool receive_low (int ours, int nearby_median, RetunePolicy const& policy);

  // Returns the band to switch to, or an empty string to stay.
  //   current        - current band
  //   minutes_here   - minutes since arriving on the current band
  //   busy           - a QSO is in progress or TX is active
  QString decide_hop (QString const& current, QList<BandScore> const& scores,
                      double minutes_here, bool busy, Observed const& here,
                      HopPolicy const& policy, QString * why = nullptr);

  // NOAA SWPC JSON parsers. Return false if nothing usable was found.
  //   f107: https://services.swpc.noaa.gov/json/f107_cm_flux.json
  //   kp:   https://services.swpc.noaa.gov/products/noaa-planetary-k-index.json
  bool parse_f107 (QByteArray const& json, double& sfi);
  bool parse_kp (QByteArray const& json, double& kp);
}

#endif
