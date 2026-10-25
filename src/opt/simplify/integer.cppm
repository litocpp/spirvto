module spirvto:opt.simplify.integer;

import rstd;
import :module;
import :opt.support;

using namespace rstd::prelude;

namespace spirvto {
auto fold_integer(Module &module, const Instruction &instruction)
    -> Result<Option<FoldResult>, Error>;
auto rewrite_integer(Module &module, const Instruction &instruction)
    -> Result<Option<InstructionData>, Error>;
auto rewrite_integer_offsets(Module &module) -> Result<Word, Error>;
} // namespace spirvto
