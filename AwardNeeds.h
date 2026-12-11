// Award and event awareness for passive operation.
//
// tools/wavelog_needs_sync.py writes award_needs.json from Wavelog: which
// DXCC entities are still needed for an award (for WAS that is Alaska and
// Hawaii until worked and confirmed) and which digital contests are on the
// calendar. MainWindow loads it and uses it to rank CQing stations.
//
// Pure logic, no GUI, so it is unit tested in tests/test_passive_logic.cpp.

#ifndef AWARD_NEEDS_H
#define AWARD_NEEDS_H

#include <QByteArray>
#include <QHash>
#include <QList>
#include <QString>
#include <QStringList>

class AwardNeeds
{
public:
  struct Contest {
    QString name;
    qint64 start_ms = 0;
    qint64 end_ms = 0;
  };

  // Parses the JSON written by the sync script. Returns false and keeps the
  // previous contents when the document is not usable.
  bool load (QByteArray const& json, QString * error = nullptr);

  bool empty () const { return m_needs.isEmpty () && m_contests.isEmpty (); }
  int need_count () const { return m_needs.size (); }
  QString updated () const { return m_updated; }

  // "WAS: Alaska" when the entity named in a JTDX country string
  // ("NA,Alaska,1,1") is still needed for an award, otherwise empty.
  QString need_reason (QString const& country_string) const;

  // The contest running at now_ms, or one with an empty name.
  Contest active_contest (qint64 now_ms) const;
  QList<Contest> const& contests () const { return m_contests; }

  // The word after "CQ" in a directed CQ ("CQ POTA K1ABC FN42" -> "POTA"),
  // or empty for a plain CQ. Numeric frequency CQs ("CQ 145 ...") are ignored.
  static QString cq_tag (QString const& message);

  // A park activator, worked with the ordinary FT8 exchange.
  static bool is_pota_tag (QString const& tag);

  // A contest CQ that expects a contest exchange JTDX cannot send
  // (ARRL RTTY Roundup, Field Day, VHF contests, WW Digi).
  static bool is_contest_tag (QString const& tag);

private:
  QHash<QString, QString> m_needs;   // upper-case entity name -> reason
  QList<Contest> m_contests;
  QString m_updated;
};

#endif
