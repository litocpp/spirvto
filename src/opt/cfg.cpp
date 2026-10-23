module;
#include <rstd/macro.hpp>
module spirvto;
import :opt.cfg;
import :opt.semantics;
import rstd;

using namespace rstd::prelude;
using namespace rstd::literals;
using rstd::collections::BTreeMap;
using spirvto::spv::Op;

namespace spirvto {
static auto contains(slice<Word> values, Word value) -> bool {
  for (auto candidate : values)
    if (candidate == value)
      return true;
  return false;
}

static auto pinned(const Module &module, Word id) -> bool {
  if (!module.has_annotations(id))
    return false;
  for (const auto &use : module.uses(id)) {
    auto *user = module.instruction(use.instruction);
    if (user && user->op != Op::Name && module.is_annotation(use.instruction))
      return true;
  }
  return false;
}

static auto erase_names(const Module &module, ModuleEdit &edit, Word id)
    -> Result<bool, Error> {
  bool changed = false;
  for (const auto &use : module.uses(id)) {
    auto *user = module.instruction(use.instruction);
    if (user && user->op == Op::Name)
      changed |= rstd_try(edit.erase(use.instruction));
  }
  return Ok(changed);
}

struct FlowBlock {
  const BasicBlock *block = nullptr;
  Vec<Word> successors;
  bool target = false;
  bool loop = false;
  bool live = false;
  Word folded = 0;
  Option<usize> selection;
};

class FlowGraph {
  const ControlFlow &cfg;
  BTreeMap<u32, usize> indices;

public:
  Vec<FlowBlock> blocks;
  explicit FlowGraph(const ControlFlow &input) : cfg(input) {
    for (const auto &block : cfg.blocks()) {
      (void)indices.insert(u32(block.id), blocks.len());
      blocks.push(FlowBlock{&block, block.successors.clone()});
    }
    for (const auto &block : cfg.blocks()) {
      if (auto *merge = get(block.merge))
        merge->target = true;
      if (auto *continuation = get(block.continue_target))
        continuation->target = true;
    }
    for (const auto &block : cfg.blocks()) {
      if (!block.continue_target)
        continue;
      Vec<Word> pending;
      pending.push(Word(block.id));
      pending.push(Word(block.continue_target));
      BTreeMap<u32, bool> visited;
      for (usize head{}; head < pending.len(); ++head) {
        auto id = pending[head];
        if (id == block.merge || visited.contains_key(u32(id)))
          continue;
        (void)visited.insert(u32(id), true);
        auto *current = get(id);
        if (!current)
          continue;
        current->loop = true;
        for (auto successor : current->successors)
          pending.push(Word(successor));
        if (current->block->merge)
          pending.push(Word(current->block->merge));
        if (current->block->continue_target)
          pending.push(Word(current->block->continue_target));
      }
    }
  }
  auto get(Word id) -> FlowBlock * {
    auto index = indices.get(u32(id));
    return index.is_some() ? &blocks[**index] : nullptr;
  }
  auto get(Word id) const -> const FlowBlock * {
    auto index = indices.get(u32(id));
    return index.is_some() ? &blocks[**index] : nullptr;
  }
  void mark(Word root) {
    Vec<Word> pending;
    pending.push(Word(root));
    for (usize head{}; head < pending.len(); ++head) {
      auto *current = get(pending[head]);
      if (!current || current->live)
        continue;
      current->live = true;
      for (auto successor : current->successors)
        pending.push(Word(successor));
      if (current->block->merge && current->selection.is_none())
        pending.push(Word(current->block->merge));
      if (current->block->continue_target)
        pending.push(Word(current->block->continue_target));
    }
  }
  auto selection_is_linear(const Module &module, const FlowBlock &header) const
      -> bool {
    for (auto successor : header.successors) {
      Word id = successor;
      usize remaining = blocks.len();
      while (id != header.block->merge) {
        if (remaining == usize(0))
          return false;
        --remaining;
        auto *current = get(id);
        if (!current || current->target || current->loop ||
            current->block->merge || current->block->terminator.is_none() ||
            current->successors.len() != usize(1))
          return false;
        auto *terminator = module.instruction(*current->block->terminator);
        if (!terminator || terminator->op != Op::Branch)
          return false;
        id = current->successors[usize(0)];
      }
    }
    return true;
  }
};

static auto fold_branches(const Module &module, FlowGraph &graph)
    -> Result<bool, Error> {
  bool changed = false;
  for (auto &state : graph.blocks) {
    const auto &block = *state.block;
    if (state.loop || state.target || block.terminator.is_none())
      continue;
    auto handle = *block.terminator;
    auto *terminator = module.instruction(handle);
    Word selected = 0;
    if (terminator->op == Op::BranchConditional) {
      auto value = integer_value(module, terminator->value(1));
      if (value.is_some() && value->shape.boolean)
        selected = terminator->value(value->bits ? 2 : 3);
      else if (terminator->value(2) == terminator->value(3))
        selected = terminator->value(2);
    } else if (terminator->op == Op::Switch) {
      auto value = integer_value(module, terminator->value(1));
      if (value.is_some() && !value->shape.boolean) {
        auto targets = rstd_try(module.switch_targets(handle));
        selected = targets.default_target;
        for (const auto &item : targets.cases)
          if ((item.literal & integer_mask(value->shape.width)) ==
              value->bits) {
            selected = item.target;
            break;
          }
      }
    }
    if (!selected)
      continue;
    if (block.merge) {
      if (!graph.selection_is_linear(module, state))
        continue;
      for (auto instruction : block.instructions)
        if (module.instruction(instruction)->op == Op::SelectionMerge)
          state.selection = Some(usize(instruction));
      if (state.selection.is_none())
        continue;
    }
    state.folded = selected;
    state.successors.clear();
    state.successors.push(Word(selected));
    changed = true;
  }
  return Ok(changed);
}

static auto remove_unreachable(Module &module, const ControlFlow &cfg,
                               ControlFlowReport &report)
    -> Result<bool, Error> {
  FlowGraph graph(cfg);
  rstd_try(fold_branches(module, graph));
  for (const auto &function : cfg.functions())
    if (!function.blocks.is_empty())
      graph.mark(function.blocks[usize(0)]);
  for (usize remaining = graph.blocks.len(); remaining > usize(0);
       --remaining) {
    bool retained = false;
    for (auto &state : graph.blocks) {
      if (state.live)
        continue;
      bool keep = false;
      for (auto handle : state.block->instructions) {
        auto *instruction = module.instruction(handle);
        if (!instruction->result)
          continue;
        keep |= pinned(module, instruction->result);
        for (const auto &use : module.uses(instruction->result)) {
          auto *user = module.instruction(use.instruction);
          if (!user || user->op == Op::Name)
            continue;
          auto *owner = graph.get(user->block);
          if (!owner || !owner->live)
            continue;
          if (owner->folded && owner->block->terminator.is_some() &&
              use.instruction == *owner->block->terminator) {
            keep |= owner->folded == instruction->result;
            continue;
          }
          if (owner->selection.is_some() &&
              use.instruction == *owner->selection)
            continue;
          if (user->op == Op::Phi) {
            auto incoming = rstd_try(module.phi_incoming(use.instruction));
            for (const auto &item : incoming) {
              auto *parent = graph.get(item.parent);
              if (parent && parent->live &&
                  contains(parent->successors.as_slice(), user->block) &&
                  (item.value == instruction->result ||
                   item.parent == instruction->result))
                keep = true;
            }
          } else {
            keep = true;
          }
        }
      }
      if (keep) {
        graph.mark(state.block->id);
        retained = true;
      }
    }
    if (!retained)
      break;
  }

  auto edit = module.edit();
  bool changed = false;
  for (const auto &state : graph.blocks) {
    const auto &block = *state.block;
    if (!state.live) {
      for (auto handle : block.instructions) {
        auto *instruction = module.instruction(handle);
        if (instruction->result)
          rstd_try(erase_names(module, edit, instruction->result));
        rstd_try(edit.erase(handle));
      }
      ++report.blocks;
      changed = true;
      continue;
    }
    if (state.folded) {
      rstd_try(edit.replace(*block.terminator,
                            InstructionData::branch(state.folded)));
      if (state.selection.is_some())
        rstd_try(edit.erase(*state.selection));
      ++report.branches;
      changed = true;
    }
    for (auto handle : block.instructions) {
      auto *instruction = module.instruction(handle);
      if (instruction->op != Op::Phi)
        continue;
      auto original = rstd_try(module.phi_incoming(handle));
      Vec<PhiIncoming> incoming;
      for (const auto &item : original) {
        auto *parent = graph.get(item.parent);
        if (parent && parent->live &&
            contains(parent->successors.as_slice(), block.id))
          incoming.push(PhiIncoming{item.value, item.parent});
      }
      if (incoming.is_empty()) {
        Vec<Word> operands;
        operands.push(Word(instruction->type));
        operands.push(Word(instruction->result));
        rstd_try(edit.replace(
            handle, InstructionData{Op::Undef, rstd::move(operands)}));
        rstd_try(
            edit.move_before(handle, cfg.functions()[usize(0)].instruction));
        ++report.phis;
        changed = true;
        continue;
      }
      auto replacement = incoming[usize(0)].value;
      bool same = true;
      for (const auto &item : incoming)
        same &= item.value == replacement;
      auto *definition = module.definition(replacement);
      if (same && definition && definition->op != Op::Phi &&
          replaceable(module, *instruction, replacement)) {
        rstd_try(edit.replace_all_uses(instruction->result, replacement));
        rstd_try(edit.erase(handle));
      } else if (incoming.len() != original.len()) {
        rstd_try(edit.replace(
            handle, InstructionData::phi(instruction->type, instruction->result,
                                         incoming.as_slice())));
      } else {
        continue;
      }
      ++report.phis;
      changed = true;
    }
  }
  if (changed)
    rstd_try(edit.commit());
  return Ok(changed);
}

static auto merge_blocks(Module &module, const ControlFlow &cfg,
                         ControlFlowReport &report) -> Result<bool, Error> {
  FlowGraph graph(cfg);
  BTreeMap<u32, bool> consumed;
  auto edit = module.edit();
  bool changed = false;
  for (const auto &state : graph.blocks) {
    const auto *block = state.block;
    if (consumed.contains_key(u32(block->id)) || state.target || state.loop ||
        block->merge || block->terminator.is_none())
      continue;
    Vec<const BasicBlock *> chain;
    chain.push(static_cast<const BasicBlock *>(block));
    for (usize remaining = graph.blocks.len(); remaining > usize(0);
         --remaining) {
      if (block->terminator.is_none() || block->successors.len() != usize(1) ||
          module.instruction(*block->terminator)->op != Op::Branch)
        break;
      auto *successor = graph.get(block->successors[usize(0)]);
      if (!successor || successor->target || successor->loop ||
          successor->block->merge ||
          successor->block->predecessors.len() != usize(1) ||
          successor->block->predecessors[usize(0)] != block->id ||
          successor->block->id == state.block->id ||
          consumed.contains_key(u32(successor->block->id)) ||
          pinned(module, successor->block->id))
        break;
      bool phi = false;
      for (auto handle : successor->block->instructions)
        phi |= module.instruction(handle)->op == Op::Phi;
      if (phi)
        break;
      block = successor->block;
      chain.push(static_cast<const BasicBlock *>(block));
      (void)consumed.insert(u32(block->id), true);
    }
    if (chain.len() == usize(1))
      continue;
    (void)consumed.insert(u32(state.block->id), true);
    auto anchor = *state.block->terminator;
    for (usize index(1); index < chain.len(); ++index) {
      auto *next = chain[index];
      for (auto handle : next->instructions) {
        if (handle == next->label)
          continue;
        if (index + usize(1) < chain.len() && next->terminator.is_some() &&
            handle == *next->terminator)
          rstd_try(edit.erase(handle));
        else
          rstd_try(edit.move_before(handle, anchor));
      }
      rstd_try(erase_names(module, edit, next->id));
      rstd_try(edit.replace_all_uses(next->id, state.block->id));
      rstd_try(edit.erase(next->label));
      ++report.merged;
    }
    rstd_try(edit.erase(anchor));
    changed = true;
  }
  if (changed)
    rstd_try(edit.commit());
  return Ok(changed);
}

static auto remove_functions(Module &module, const ControlFlow &cfg,
                             ControlFlowReport &report) -> Result<bool, Error> {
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
    return Ok(false);
  for (const auto &function : cfg.functions()) {
    bool keep = false;
    for (auto handle : function.instructions) {
      auto *instruction = module.instruction(handle);
      if (!instruction->result)
        continue;
      keep |= pinned(module, instruction->result);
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
  bool changed = false;
  for (const auto &function : cfg.functions()) {
    if (live.contains_key(u32(function.id)))
      continue;
    for (auto handle : function.instructions) {
      auto *instruction = module.instruction(handle);
      if (instruction->result)
        rstd_try(erase_names(module, edit, instruction->result));
      rstd_try(edit.erase(handle));
    }
    ++report.functions;
    changed = true;
  }
  if (changed)
    rstd_try(edit.commit());
  return Ok(changed);
}

auto optimize_control_flow(Module &module) -> Result<ControlFlowReport, Error> {
  ControlFlowReport report;
  auto cfg = rstd_try(module.control_flow());
  if (!module.has_extension("SPV_KHR_maximal_reconvergence"_str)) {
    if (rstd_try(remove_unreachable(module, cfg, report)))
      cfg = rstd_try(module.control_flow());
    if (rstd_try(merge_blocks(module, cfg, report)))
      cfg = rstd_try(module.control_flow());
  }
  rstd_try(remove_functions(module, cfg, report));
  return Ok(report);
}
} // namespace spirvto
