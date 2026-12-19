// Finds award targets that are on the air near us right now, from PSK
// Reporter reception reports, so the band planner can go where they are
// being heard. What counts as a target comes from AwardNeeds (entities,
// callsigns, grids), so new awards need no change here.
//
// Pure logic with no GUI or network dependency so it can be unit tested.

#ifndef AWARD_SPOTTER_H
#define AWARD_SPOTTER_H

#include <functional>

#include <QByteArray>
#include <QList>
#include <QString>
#include <QStringList>

namespace AwardSpotter
{
  // One PSK Reporter reception report.
  struct Report {
    QString sender;
    QString sender_grid;
    QString receiver;
    QString receiver_grid;
    qint64 hz = 0;
    int snr = 0;
    qint64 when_ms = 0;
  };

  // A needed station heard by a receiver near us.
  struct Spot {
    QString call;
    QString reason;         // "WAS: Hawaii"
    QString band;           // "20m"
    QString receiver;
    int snr = 0;
    double km = 0.;         // receiver to us
    qint64 when_ms = 0;
  };

  QList<Report> parse_reports (QByteArray const& xml);

  // "20m" for a dial or audio frequency in Hz, empty outside the HF/6 m bands.
  QString band_for_hz (qint64 hz);

  // Great-circle distance between two Maidenhead grids, -1 if either is invalid.
  double distance_km (QString const& grid_a, QString const& grid_b);

  // `need` returns the award reason for (call, grid), or empty.
  using NeedFn = std::function<QString (QString const& call, QString const& grid)>;

  // Reports of needed stations, heard within max_km of my_grid and no older
  // than max_age_s, one per station and band (the latest).
  QList<Spot> find_spots (QList<Report> const& reports, QString const& my_grid,
                          NeedFn const& need, double max_km, qint64 now_ms,
                          int max_age_s = 20 * 60);

  // Merge new spots into the kept ones and drop those older than max_age_s.
  QList<Spot> merge (QList<Spot> const& kept, QList<Spot> const& fresh,
                     qint64 now_ms, int max_age_s = 20 * 60);

  // The spot on the band with the most needed stations, the strongest one
  // there; an empty band when there is nothing.
  Spot best (QList<Spot> const& spots);

  // The PSK Reporter query string (after "?") for the next poll. Polls take
  // turns between what is heard near us (my 4-character grid, which finds
  // every target kind) and the targets' own grid fields and callsigns.
  QString next_query (QString const& my_grid, QStringList const& fields,
                      QStringList const& calls, QString const& mode, int & cursor);

  // How many distinct stations a typical receiver within max_km of my_grid
  // heard on `band` since since_ms: the median over receivers other than
  // `self` that heard at least min_heard. -1 if fewer than min_receivers
  // qualify.
  int nearby_heard_median (QList<Report> const& reports, QString const& my_grid,
                           QString const& band, QString const& self, qint64 since_ms,
                           double max_km = 300., int min_receivers = 2, int min_heard = 5);

  // The 4-character grid squares (other than mine) whose centers lie within
  // max_km of my_grid, nearest first.
  QStringList squares_near (QString const& my_grid, double max_km);
}

#endif
