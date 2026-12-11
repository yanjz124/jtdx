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
  QHash<QString, QString> needs;
  for (auto const& v : root.value (QStringLiteral ("needed_entities")).toArray ()) {
    QJsonObject o = v.toObject ();
    QString entity = o.value (QStringLiteral ("entity")).toString ().trimmed ();
    if (entity.isEmpty ()) continue;
    QString award = o.value (QStringLiteral ("award")).toString ().trimmed ();
    needs.insert (entity.toUpper (), award.isEmpty () ? entity : award + QStringLiteral (": ") + entity);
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
  return m_needs.value (name);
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
