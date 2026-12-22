#pragma once
#include <stdint.h>
struct Placement {
  bool valid;
  double ui_residency, spill_penalty;
  bool remove_hctput;
};
inline Placement evaluate(uint64_t ui, uint64_t uiP, uint64_t bg,
                          uint64_t bgP) {
  if (!ui || !bg || uiP > ui || bgP > bg)
    return {};
  double r = double(uiP) / ui, penalty = 0.2 * double(bgP) / bg;
  return {true, r, penalty, r - penalty < 0.95};
}
