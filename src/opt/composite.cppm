module spirvto:opt.composite;

import rstd;
import :module;
import :opt.support;

using namespace rstd::prelude;

namespace spirvto {
auto fold_composite(const Module &module, const Instruction &instruction)
    -> Option<FoldResult>;
} // namespace spirvto
