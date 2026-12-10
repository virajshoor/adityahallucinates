#pragma once

#include "board/board.hpp"
#include "nnue/nnue.hpp"
#include <string>

namespace ah {

void set_eval_mode(const std::string& mode);
Value classical_evaluate(const Position& pos);
Value evaluate(const Position& pos);
Value evaluate(const Position& pos, const NnueAccumulator* acc);

}
