module spirvto:opt.simplify.bitcast;

import rstd;
import :module;

using namespace rstd::prelude;

namespace spirvto {
auto rewrite_bitcast(const Module &module, const Instruction &instruction)
    -> Option<InstructionData>;
} // namespace spirvto
