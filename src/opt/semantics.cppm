module spirvto:opt.semantics;

import rstd;
import :module;
import :opt.support;

using namespace rstd::prelude;

namespace spirvto {
auto has_non_name_annotations(const Module &module, Word id) -> bool;
auto erase_names(const Module &module, ModuleEdit &edit, Word id)
    -> Result<bool, Error>;
auto integer_shape(const Module &module, Word type) -> Option<IntegerShape>;
auto integer_value(const Module &module, Word id) -> Option<IntegerValue>;
auto integer_mask(Word width) -> uint64_t;
auto locally_pure(spv::Op op) -> bool;
auto can_rewrite_result(const Module &module, Word id) -> bool;
auto can_eliminate_if_unused(const Module &module,
                             const Instruction &instruction) -> bool;
auto can_common(const Module &module, const Instruction &instruction) -> bool;
auto replaceable(const Module &module, const Instruction &instruction, Word id)
    -> bool;
} // namespace spirvto
