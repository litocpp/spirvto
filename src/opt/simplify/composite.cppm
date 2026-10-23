module spirvto:opt.simplify.composite;

import rstd;
import :module;
import :opt.support;

using namespace rstd::prelude;

namespace spirvto {
auto fold_composite(const Module &module, const Instruction &instruction)
    -> Option<FoldResult>;
auto rewrite_composite(const Module &module, const Instruction &instruction)
    -> Option<InstructionData>;
} // namespace spirvto
