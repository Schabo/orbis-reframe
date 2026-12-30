#pragma once

#include <QMenu>

#include <functional>

// The Speed submenu of a clip's menu, the same on the timeline and in clip
// mode: slow motion (4K 120 fps at 0.25x shows every source frame at a 30 fps
// output) to a 16x fast forward, for the long stretches of a ride. `current`
// is checked; `picked` gets the one chosen.
QMenu *addSpeedMenu(QMenu &menu, double current, const std::function<void(double)> &picked);
