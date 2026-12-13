#include "QuietFreq.h"

#include <QtGlobal>

namespace QuietFreq
{

int gap_at (QList<int> const& occupied, int hz)
{
  int gap = kCap;
  for (int f : occupied) gap = qMin (gap, qAbs (hz - f) - kWidth);
  return gap;
}

Pick pick (QList<Heard> const& heard, bool tx_first, qint64 now_ms, int current_hz,
           QList<int> const& avoid, int lo, int hi, qint64 window_ms, int keep_gap)
{
  QList<int> ours, all;
  for (auto const& h : heard) {
    if (now_ms - h.ms > window_ms) continue;
    all << h.hz;
    if (h.first == tx_first) ours << h.hz;
  }
  // We transmit in nearly every one of our periods, so we rarely hear it:
  // a handful of signals from listen cycles says little. Below kMinOurs,
  // judge by everything heard; busy spots tend to be busy in both periods.
  QList<int> occ = ours.size () >= kMinOurs ? ours : all;
  Pick p;
  p.used = occ.size ();
  occ << avoid;

  int top = hi - kWidth;
  if (current_hz >= lo && current_hz <= top) {
    int g = gap_at (occ, current_hz);
    if (g >= keep_gap) { p.hz = current_hz; p.gap = g; p.kept = true; return p; }
  }
  int anchor = (current_hz >= lo && current_hz <= top) ? current_hz : 1500;
  for (int hz = lo; hz <= top; hz += 5) {
    int g = gap_at (occ, hz);
    // Most space wins; among equals, move the least.
    if (p.hz < 0 || g > p.gap || (g == p.gap && qAbs (hz - anchor) < qAbs (p.hz - anchor))) {
      p.hz = hz;
      p.gap = g;
    }
  }
  return p;
}

}
