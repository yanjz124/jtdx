#include "AwardNeeds.h"

#include <QDateTime>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QRegularExpression>

bool AwardNeeds::load (QByteArray const& json, QString * error)
{
  QJsonParseError pe;
  QJsonDocument doc = QJsonDocument::fromJson (json, &pe);
  if (pe.error != QJsonParseError::NoError || !doc.isObject ()) {
    if (error) *error = pe.error != QJsonParseError::NoError ? pe.errorString () : QStringLiteral ("not a JSON object");
    return false;
  }
  QJsonObject root = doc.object ();
  auto reason_for = [] (QJsonObject const& o, QString const& what) {
    QString award = o.value (QStringLiteral ("award")).toString ().trimmed ();
    return award.isEmpty () ? what : award + QStringLiteral (": ") + what;
  };
  auto upper_list = [] (QJsonValue const& v) {
    QStringList out;
    for (auto const& x : v.toArray ()) {
      QString s = x.toString ().trimmed ().toUpper ();
      if (!s.isEmpty ()) out << s;
    }
    return out;
  };
  QHash<QString, EntityNeed> needs;
  for (auto const& v : root.value (QStringLiteral ("needed_entities")).toArray ()) {
    QJsonObject o = v.toObject ();
    QString entity = o.value (QStringLiteral ("entity")).toString ().trimmed ();
    if (entity.isEmpty ()) continue;
    EntityNeed n;
    n.reason = reason_for (o, entity);
    n.grids = upper_list (o.value (QStringLiteral ("grids")));
    n.countries = upper_list (o.value (QStringLiteral ("countries")));
    needs.insert (entity.toUpper (), n);
  }
  QHash<QString, QString> calls;
  for (auto const& v : root.value (QStringLiteral ("needed_calls")).toArray ()) {
    QJsonObject o = v.toObject ();
    QString call = o.value (QStringLiteral ("call")).toString ().trimmed ().toUpper ();
    if (!call.isEmpty ()) calls.insert (call, reason_for (o, call));
  }
  QList<QPair<QString, QString>> grids;
  for (auto const& v : root.value (QStringLiteral ("needed_grids")).toArray ()) {
    QJsonObject o = v.toObject ();
    QString grid = o.value (QStringLiteral ("grid")).toString ().trimmed ().toUpper ();
    if (grid.length () >= 2) grids << qMakePair (grid, reason_for (o, grid));
  }
  QList<Contest> contests;
  for (auto const& v : root.value (QStringLiteral ("contests")).toArray ()) {
    QJsonObject o = v.toObject ();
    Contest c;
    c.name = o.value (QStringLiteral ("name")).toString ().trimmed ();
    QDateTime start = QDateTime::fromString (o.value (QStringLiteral ("start")).toString (), Qt::ISODate);
    QDateTime end = QDateTime::fromString (o.value (QStringLiteral ("end")).toString (), Qt::ISODate);
    if (c.name.isEmpty () || !start.isValid () || !end.isValid () || end <= start) continue;
    c.start_ms = start.toMSecsSinceEpoch ();
    c.end_ms = end.toMSecsSinceEpoch ();
    contests << c;
  }
  m_needs = needs;
  m_calls = calls;
  m_grids = grids;
  m_contests = contests;
  m_updated = root.value (QStringLiteral ("updated")).toString ();
  return true;
}

QString AwardNeeds::need_reason (QString const& country_string) const
{
  if (m_needs.isEmpty ()) return QString ();
  // JTDX country strings are "continent,name,cqz,ituz".
  QString name = country_string.section (QLatin1Char (','), 1, 1).trimmed ().toUpper ();
  if (name.isEmpty ()) name = country_string.trimmed ().toUpper ();
  return m_needs.value (name).reason;
}

QString AwardNeeds::need_for_station (QString const& country_string, QString const& call,
                                      QString const& grid) const
{
  QString c = call.trimmed ().toUpper ();
  if (!c.isEmpty () && m_calls.contains (c)) return m_calls.value (c);
  QString r = need_reason (country_string);
  if (!r.isEmpty ()) return r;
  QString g = grid.trimmed ().toUpper ();
  if (g.length () < 2) return QString ();
  QString country = country_string.section (QLatin1Char (','), 1, 1).trimmed ().toUpper ();
  if (country.isEmpty ()) country = country_string.trimmed ().toUpper ();
  for (auto const& n : m_needs) {
    if (!n.countries.isEmpty () && !n.countries.contains (country)) continue;
    for (auto const& p : n.grids) if (g.startsWith (p)) return n.reason;
  }
  for (auto const& p : m_grids) if (g.startsWith (p.first)) return p.second;
  return QString ();
}

QStringList AwardNeeds::spot_fields () const
{
  QStringList out;
  auto add = [&out] (QString const& g) {
    QString f = g.left (2);
    if (f.length () == 2 && !out.contains (f)) out << f;
  };
  for (auto const& n : m_needs) for (auto const& g : n.grids) add (g);
  for (auto const& p : m_grids) add (p.first);
  out.sort ();
  return out;
}

QStringList AwardNeeds::spot_calls () const
{
  QStringList out = m_calls.keys ();
  out.sort ();
  return out;
}

AwardNeeds::Contest AwardNeeds::active_contest (qint64 now_ms) const
{
  for (auto const& c : m_contests) {
    if (now_ms >= c.start_ms && now_ms < c.end_ms) return c;
  }
  return Contest {};
}

QString AwardNeeds::cq_tag (QString const& message)
{
  QStringList w = message.simplified ().toUpper ().split (QLatin1Char (' '));
  if (w.size () < 3 || w.at (0) != QLatin1String ("CQ")) return QString ();
  static QRegularExpression const tagRe (QStringLiteral ("^[A-Z]{1,4}$"));
  return tagRe.match (w.at (1)).hasMatch () ? w.at (1) : QString ();
}

bool AwardNeeds::is_pota_tag (QString const& tag)
{
  return tag == QLatin1String ("POTA");
}

bool AwardNeeds::is_contest_tag (QString const& tag)
{
  return tag == QLatin1String ("TEST") || tag == QLatin1String ("RU")
      || tag == QLatin1String ("FD") || tag == QLatin1String ("WW")
      || tag == QLatin1String ("BU") || tag == QLatin1String ("FTRU");
}
