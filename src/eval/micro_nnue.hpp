#pragma once

#include "board/board.hpp"

namespace ah {

bool micro_nnue_ready();
Value evaluate_micro_nnue(const Position& pos);

} // namespace ah
