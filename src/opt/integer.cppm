module spirvto:opt.integer;

import rstd;
import :module;
import :opt.support;

using namespace rstd::prelude;

namespace spirvto {
auto fold_integer(Module &module, const Instruction &instruction)
    -> Result<Option<FoldResult>, Error>;
} // namespace spirvto
