module;
#include <rstd/macro.hpp>
module spirvto;
import :opt.symbols;
import :opt.semantics;
import rstd;

using namespace rstd::prelude;
using rstd::collections::BTreeMap;
using spirvto::spv::Op;

namespace spirvto {
auto remove_unused_functions(Module &module, const ControlFlow &cfg)
    -> Result<Word, Error> {
  Vec<Word> pending;
  bool entry = false;
  for (const auto &instruction : module.instructions()) {
    if (instruction.erased)
      continue;
    if (instruction.op == Op::EntryPoint) {
      pending.push(Word(instruction.value(2)));
      entry = true;
    }
  }
  if (!entry)
    return Ok(Word(0));
  for (const auto &function : cfg.functions()) {
    bool keep = false;
    for (auto handle : function.instructions) {
      auto *instruction = module.instruction(handle);
      if (!instruction->result)
        continue;
      keep |= has_non_name_annotations(module, instruction->result);
      for (const auto &use : module.uses(instruction->result)) {
        auto *user = module.instruction(use.instruction);
        if (!user || user->op == Op::Name || user->op == Op::EntryPoint ||
            user->function == function.id)
          continue;
        if (instruction->result == function.id &&
            user->op == Op::FunctionCall && use.operand == 3)
          continue;
        keep = true;
      }
    }
    if (keep)
      pending.push(Word(function.id));
  }
  BTreeMap<u32, bool> live;
  for (usize head{}; head < pending.len(); ++head) {
    auto id = pending[head];
    if (live.contains_key(u32(id)))
      continue;
    (void)live.insert(u32(id), true);
    auto *function = cfg.function(id);
    if (function)
      for (auto call : function->calls)
        pending.push(Word(module.instruction(call)->value(3)));
  }
  auto edit = module.edit();
  Word removed = 0;
  for (const auto &function : cfg.functions()) {
    if (live.contains_key(u32(function.id)))
      continue;
    for (auto handle : function.instructions) {
      auto *instruction = module.instruction(handle);
      if (instruction->result)
        rstd_try(erase_names(module, edit, instruction->result));
      rstd_try(edit.erase(handle));
    }
    ++removed;
  }
  if (removed)
    rstd_try(edit.commit());
  return Ok(removed);
}

} // namespace spirvto
