module;
#include <rstd/macro.hpp>
module spirvto;
import :opt.local;
import :opt.cse;
import :opt.support;
import :opt.semantics;
import :opt.simplify;
import rstd;

using namespace rstd::prelude;
using rstd::collections::BTreeMap;

namespace spirvto {
struct CseSlot {
  uint64_t hash = 0;
  usize order{};
  bool registered = false;
  bool queued = false;
};

class LocalOptimizer {
  Module &module;
  LocalOptimizationReport report;
  Vec<CseSlot> slots;
  Vec<usize> pending;
  usize head{};
  BTreeMap<u64, Vec<usize>> expressions;

  void enqueue(usize handle) {
    if (handle >= slots.len() || slots[handle].queued)
      return;
    const auto *instruction = module.instruction(handle);
    if (!instruction || instruction->erased || !instruction->function ||
        !instruction->block || !instruction->result ||
        !can_eliminate_if_unused(module, *instruction))
      return;
    slots[handle].queued = true;
    pending.push(usize(handle));
  }

  void unregister(usize handle) {
    auto &slot = slots[handle];
    if (!slot.registered)
      return;
    slot.registered = false;
    auto key = u64(slot.hash);
    auto bucket = expressions.get_mut(key);
    if (bucket.is_some()) {
      (**bucket).retain([&](usize candidate) { return candidate != handle; });
      if ((**bucket).is_empty())
        (void)expressions.remove(key);
    }
  }

  void enqueue_dependencies(slice<Word> ids) {
    for (auto id : ids) {
      auto handle = module.definition_index(id);
      if (handle.is_some())
        enqueue(*handle);
    }
  }

  auto erase(usize handle) -> Result<bool, Error> {
    auto dependencies = module.instruction(handle)->ids.clone();
    unregister(handle);
    auto removed = rstd_try(module.erase_result(handle));
    if (removed)
      enqueue_dependencies(dependencies.as_slice());
    return Ok(removed);
  }

  auto replace(usize handle, Word replacement) -> Result<bool, Error> {
    auto result = module.instruction(handle)->result;
    Vec<usize> users;
    for (const auto &use : module.uses(result))
      users.push(usize(use.instruction));
    auto dependencies = module.instruction(handle)->ids.clone();
    unregister(handle);
    auto removed = rstd_try(module.replace_result(handle, replacement));
    if (removed)
      enqueue_dependencies(dependencies.as_slice());
    for (auto user : users)
      enqueue(user);
    return Ok(removed);
  }

  auto process(usize handle) -> Result<bool, Error> {
    unregister(handle);
    auto *instruction = module.instruction(handle);
    if (!instruction || instruction->erased ||
        !can_eliminate_if_unused(module, *instruction))
      return Ok(false);
    if (!module.has_semantic_uses(instruction->result)) {
      if (rstd_try(erase(handle)))
        ++report.dead;
      return Ok(true);
    }

    auto folded = fold_composite(module, *instruction);
    if (folded.is_none())
      folded = rstd_try(fold_integer(module, *instruction));
    // Constant interning can grow the module's instruction storage.
    instruction = module.instruction(handle);
    if (folded.is_some() &&
        replaceable(module, *instruction, folded->replacement)) {
      if (rstd_try(replace(handle, folded->replacement))) {
        ++report.folded;
        switch (folded->kind) {
        case FoldKind::Integer:
          ++report.integer_folds;
          break;
        case FoldKind::Copy:
          ++report.copies_removed;
          break;
        case FoldKind::Composite:
          ++report.composites_simplified;
          break;
        }
      }
      return Ok(true);
    }

    if (!can_common(module, *instruction))
      return Ok(false);
    const ExpressionKey key{instruction->result, instruction->words.as_slice()};
    const auto hash = key.hash() ^ uint64_t(instruction->block);
    Vec<usize> candidates;
    auto bucket = expressions.get(u64(hash));
    if (bucket.is_some())
      candidates = (**bucket).clone();
    for (auto candidate : candidates) {
      auto *earlier = module.instruction(candidate);
      if (!earlier || earlier->erased || !can_common(module, *earlier) ||
          instruction->block != earlier->block ||
          instruction->function != earlier->function ||
          !key.equivalent(module, ExpressionKey{earlier->result,
                                                earlier->words.as_slice()}))
        continue;
      if (slots[candidate].order < slots[handle].order) {
        if (rstd_try(replace(handle, earlier->result)))
          ++report.commoned;
        return Ok(true);
      }
      if (rstd_try(replace(candidate, instruction->result)))
        ++report.commoned;
    }
    auto current = expressions.get_mut(u64(hash));
    if (current.is_some())
      (**current).push(usize(handle));
    else {
      Vec<usize> ids;
      ids.push(usize(handle));
      (void)expressions.insert(u64(hash), rstd::move(ids));
    }
    slots[handle].hash = hash;
    slots[handle].registered = true;
    return Ok(false);
  }

public:
  explicit LocalOptimizer(Module &input) : module(input) {
    slots.resize(module.instructions().len(), CseSlot{});
    usize order{};
    for (auto handle : module.ordered_instructions()) {
      slots[handle].order = order++;
      ++report.instructions_before;
      enqueue(handle);
    }
  }

  auto run() -> Result<LocalOptimizationReport, Error> {
    while (head < pending.len()) {
      auto handle = pending[head++];
      slots[handle].queued = false;
      rstd_try(process(handle));
    }
    for (const auto &instruction : module.instructions())
      if (!instruction.erased)
        ++report.instructions_after;
    return Ok(report);
  }
};

auto optimize_local(Module &module) -> Result<LocalOptimizationReport, Error> {
  return LocalOptimizer(module).run();
}
} // namespace spirvto
