#include "AwardSpotter.h"

#include <cmath>
#include <QHash>
#include <QSet>
#include <QUrl>
#include <algorithm>
#include <QXmlStreamReader>

#include "BandPlanner.h"

namespace AwardSpotter
{
QList<Report> parse_reports (QByteArray const& xml)
{
  QList<Report> out;
  QXmlStreamReader r (xml);
  while (!r.atEnd ()) {
    r.readNext ();
    if (!r.isStartElement () || r.name () != QLatin1String ("receptionReport")) continue;
    auto a = r.attributes ();
    Report rep;
    rep.sender = a.value ("senderCallsign").toString ().toUpper ();
    rep.sender_grid = a.value ("senderLocator").toString ().toUpper ();
    rep.receiver = a.value ("receiverCallsign").toString ().toUpper ();
    rep.receiver_grid = a.value ("receiverLocator").toString ().toUpper ();
    rep.hz = a.value ("frequency").toString ().toLongLong ();
    rep.snr = a.value ("sNR").toString ().toInt ();
    rep.when_ms = a.value ("flowStartSeconds").toString ().toLongLong () * 1000;
    if (rep.sender.isEmpty () || rep.hz <= 0 || rep.when_ms <= 0) continue;
    out << rep;
  }
  return out;
}

QString band_for_hz (qint64 hz)
{
  struct B { qint64 lo, hi; char const * name; };
  static B const bands[] = {
    {1800000, 2000000, "160m"}, {3500000, 4000000, "80m"}, {5300000, 5410000, "60m"},
    {7000000, 7300000, "40m"}, {10100000, 10150000, "30m"}, {14000000, 14350000, "20m"},
    {18068000, 18168000, "17m"}, {21000000, 21450000, "15m"}, {24890000, 24990000, "12m"},
    {28000000, 29700000, "10m"}, {50000000, 54000000, "6m"},
  };
  for (auto const& b : bands) if (hz >= b.lo && hz <= b.hi) return QString::fromLatin1 (b.name);
  return QString ();
}

double distance_km (QString const& grid_a, QString const& grid_b)
{
  double la1, lo1, la2, lo2;
  if (!BandPlanner::grid_to_latlon (grid_a, la1, lo1) || !BandPlanner::grid_to_latlon (grid_b, la2, lo2))
    return -1.;
  double const d2r = M_PI / 180.;
  double dla = (la2 - la1) * d2r, dlo = (lo2 - lo1) * d2r;
  double h = std::sin (dla / 2) * std::sin (dla / 2)
           + std::cos (la1 * d2r) * std::cos (la2 * d2r) * std::sin (dlo / 2) * std::sin (dlo / 2);
  return 2. * 6371. * std::asin (std::min (1., std::sqrt (h)));
}

QList<Spot> find_spots (QList<Report> const& reports, QString const& my_grid,
                        NeedFn const& need, double max_km, qint64 now_ms, int max_age_s)
{
  QHash<QString, Spot> keep;   // call|band -> latest
  QHash<QString, QString> reasons;
  for (auto const& rep : reports) {
    if (now_ms - rep.when_ms > qint64 (max_age_s) * 1000) continue;
    QString band = band_for_hz (rep.hz);
    if (band.isEmpty ()) continue;
    double km = distance_km (my_grid, rep.receiver_grid);
    if (km < 0. || km > max_km) continue;
    QString key = rep.sender + QLatin1Char ('|') + rep.sender_grid;
    if (!reasons.contains (key)) reasons.insert (key, need (rep.sender, rep.sender_grid));
    QString reason = reasons.value (key);
    if (reason.isEmpty ()) continue;
    QString k = rep.sender + QLatin1Char ('|') + band;
    if (keep.contains (k) && keep.value (k).when_ms >= rep.when_ms) continue;
    Spot s;
    s.call = rep.sender; s.reason = reason; s.band = band; s.receiver = rep.receiver;
    s.snr = rep.snr; s.km = km; s.when_ms = rep.when_ms;
    keep.insert (k, s);
  }
  return keep.values ();
}

QList<Spot> merge (QList<Spot> const& kept, QList<Spot> const& fresh, qint64 now_ms, int max_age_s)
{
  QHash<QString, Spot> m;
  for (auto const& list : {kept, fresh})
    for (auto const& s : list) {
      if (now_ms - s.when_ms > qint64 (max_age_s) * 1000) continue;
      QString k = s.call + QLatin1Char ('|') + s.band;
      if (!m.contains (k) || m.value (k).when_ms < s.when_ms) m.insert (k, s);
    }
  return m.values ();
}

Spot best (QList<Spot> const& spots)
{
  QHash<QString, int> stations;
  for (auto const& s : spots) ++stations[s.band];
  Spot out;
  int out_n = 0;
  for (auto const& s : spots) {
    int n = stations.value (s.band);
    if (n > out_n || (n == out_n && s.snr > out.snr)
        || (n == out_n && s.snr == out.snr && s.when_ms > out.when_ms)) {
      out = s; out_n = n;
    }
  }
  return out;
}

int nearby_heard_median (QList<Report> const& reports, QString const& my_grid,
                         QString const& band, QString const& self, qint64 since_ms,
                         double max_km, int min_receivers, int min_heard)
{
  if (my_grid.size () < 4) return -1;
  QHash<QString, QSet<QString>> heard;
  QHash<QString, bool> near;   // receiver grid -> within max_km
  for (auto const& r : reports) {
    if (r.when_ms < since_ms || r.receiver_grid.size () < 4) continue;
    auto it = near.constFind (r.receiver_grid);
    if (it == near.constEnd ()) {
      double km = distance_km (my_grid, r.receiver_grid);
      it = near.insert (r.receiver_grid, km >= 0. && km <= max_km);
    }
    if (!it.value ()) continue;
    if (!self.isEmpty () && r.receiver.toUpper () == self.toUpper ()) continue;
    if (band_for_hz (r.hz) != band) continue;
    heard[r.receiver.toUpper ()].insert (r.sender.toUpper ());
  }
  QList<int> counts;
  for (auto it = heard.constBegin (); it != heard.constEnd (); ++it)
    if (it.value ().size () >= min_heard) counts << it.value ().size ();
  if (counts.size () < min_receivers) return -1;
  std::sort (counts.begin (), counts.end ());
  int n = counts.size ();
  return n % 2 ? counts.at (n / 2) : (counts.at (n / 2 - 1) + counts.at (n / 2)) / 2;
}

QStringList squares_near (QString const& my_grid, double max_km)
{
  QString mine = my_grid.left (4).toUpper ();
  QList<QPair<double, QString>> found;
  if (mine.size () < 4) return {};
  int f0 = mine[0].unicode () - 'A', f1 = mine[1].unicode () - 'A';
  int d0 = mine[2].digitValue (), d1 = mine[3].digitValue ();
  int lon = f0 * 10 + d0, lat = f1 * 10 + d1;   // 2 deg x 1 deg squares
  for (int dlon = -3; dlon <= 3; ++dlon)
    for (int dlat = -4; dlat <= 4; ++dlat) {
      int x = lon + dlon, y = lat + dlat;
      if ((!dlon && !dlat) || x < 0 || x >= 180 || y < 0 || y >= 180) continue;
      QString sq = QString (QChar ('A' + x / 10)) + QChar ('A' + y / 10) + QChar ('0' + x % 10) + QChar ('0' + y % 10);
      double km = distance_km (mine + "ll", sq + "ll");
      if (km >= 0. && km <= max_km) found << qMakePair (km, sq);
    }
  std::sort (found.begin (), found.end ());
  QStringList out;
  for (auto const& p : found) out << p.second;
  return out;
}

QString next_query (QString const& my_grid, QStringList const& fields,
                    QStringList const& calls, QString const& mode, int & cursor)
{
  // Even polls: near us. Odd polls: the next field or callsign in turn.
  QStringList targets;
  for (auto const& f : fields) targets << QStringLiteral ("callsign=") + f + QStringLiteral ("&modify=grid");
  for (auto const& c : calls) targets << QStringLiteral ("senderCallsign=") + QString::fromLatin1 (QUrl::toPercentEncoding (c));
  QString near = QStringLiteral ("callsign=") + my_grid.left (4).toUpper () + QStringLiteral ("&modify=grid");
  QString what;
  if (targets.isEmpty () || cursor % 2 == 0) what = near;
  else what = targets.at ((cursor / 2) % targets.size ());
  ++cursor;
  return what + QStringLiteral ("&flowStartSeconds=-900&rronly=1&mode=") + mode;
}
}
