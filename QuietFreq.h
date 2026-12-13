// -*- Mode: C++ -*-
// Picks a clear audio frequency to call on. In FT8 the station we call
// transmits in the other period, so the signals that can collide with ours
// are the ones in our own TX period: mostly other callers, who often sit on
// the called station's frequency. Pure logic, no Qt widgets.
#ifndef QUIET_FREQ_H
#define QUIET_FREQ_H

#include <QList>
#include <QtGlobal>

namespace QuietFreq
{
  struct Heard
  {
    int hz = 0;           // audio offset of a decoded signal
    qint64 ms = 0;        // when it was decoded
    bool first = false;   // in the first (even) period
  };

  struct Pick
  {
    int hz = -1;          // chosen TX audio offset
    int gap = 0;          // Hz of clear space to the nearest signal edge
    int used = 0;         // signals the choice was based on
    bool kept = false;    // the current frequency was already clear
  };

  int const kWidth = 50;  // FT8 signal width, Hz
  int const kClear = 50;  // gap that counts as clear
  int const kCap = 250;   // more space than this is no better

  // Clear space between a signal at `hz` and the nearest one in `occupied`.
  int gap_at (QList<int> const& occupied, int hz);

  // Choose where to call from. Uses signals heard in our TX period over the
  // last `window_ms`, or all signals when too few were heard there; `avoid`
  // adds frequencies we know are busy (the called station: other callers
  // pile onto it). Keeps `current_hz` when it is still clear.
  Pick pick (QList<Heard> const& heard, bool tx_first, qint64 now_ms, int current_hz,
             QList<int> const& avoid = {}, int lo = 300, int hi = 2500,
             qint64 window_ms = 300000);
}

#endif
