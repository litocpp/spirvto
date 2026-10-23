module spirvto:opt.semantics;

import rstd;
import :module;
import :opt.support;

using namespace rstd::prelude;

namespace spirvto {
auto integer_shape(const Module &module, Word type) -> Option<IntegerShape>;
auto integer_value(const Module &module, Word id) -> Option<IntegerValue>;
auto integer_mask(Word width) -> uint64_t;
auto locally_pure(spv::Op op) -> bool;
auto replaceable(const Module &module, const Instruction &instruction, Word id)
    -> bool;
} // namespace spirvto
