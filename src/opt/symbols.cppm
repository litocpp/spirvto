module spirvto:opt.symbols;

import rstd;
import :module;

using namespace rstd::prelude;

namespace spirvto {
auto remove_unused_functions(Module &module, const ControlFlow &cfg)
    -> Result<Word, Error>;
} // namespace spirvto
