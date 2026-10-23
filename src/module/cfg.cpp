module spirvto;
import :module.cfg;
import rstd;

using namespace rstd::prelude;
using namespace spirvto;
using spv::Op;

auto Module::phi_incoming(usize handle) const
    -> Result<Vec<PhiIncoming>, Error> {
  const auto *i = instruction(handle);
  if (!i || i->op != Op::Phi || i->count < 3 || (i->count - 3) % 2)
    return Err(Error{ErrorKind::InvalidOperand, i ? i->offset : 0});
  Vec<PhiIncoming> incoming;
  for (Word p = 3; p < i->count; p += 2)
    incoming.push(PhiIncoming{i->value(p), i->value(p + 1)});
  return Ok(rstd::move(incoming));
}
auto Module::switch_targets(usize handle) const
    -> Result<SwitchTargets, Error> {
  const auto *i = instruction(handle);
  if (!i || i->op != Op::Switch || i->count < 3)
    return Err(Error{ErrorKind::InvalidOperand, i ? i->offset : 0});
  const auto *selector = definition(i->value(1));
  const auto *type = selector ? definition(selector->type) : nullptr;
  if (!type || type->op != Op::TypeInt || !type->value(2) ||
      type->value(2) > 64)
    return Err(Error{ErrorKind::UnsupportedType, i->offset});
  SwitchTargets targets;
  targets.selector = selector->result;
  targets.default_target = i->value(2);
  targets.width = type->value(2);
  const Word literal_words = targets.width > 32 ? 2 : 1;
  for (Word p = 3; p < i->count; p += literal_words + 1) {
    if (literal_words >= i->count - p)
      return Err(Error{ErrorKind::InvalidOperand, i->offset + p});
    uint64_t literal = i->value(p);
    if (literal_words == 2)
      literal |= uint64_t(i->value(p + 1)) << 32;
    if (targets.width < 64)
      literal &= (uint64_t(1) << targets.width) - 1;
    targets.cases.push(SwitchCase{literal, i->value(p + literal_words)});
  }
  return Ok(rstd::move(targets));
}
auto ControlFlow::function(Word id) const -> const Function * {
  const auto found = function_indices_.get(u32(id));
  return found.is_some() ? &functions_[**found] : nullptr;
}
auto ControlFlow::block(Word id) const -> const BasicBlock * {
  const auto found = block_indices_.get(u32(id));
  return found.is_some() ? &blocks_[**found] : nullptr;
}
static auto block_terminator(Op op) -> bool {
  switch (op) {
  case Op::Branch:
  case Op::BranchConditional:
  case Op::Switch:
  case Op::Return:
  case Op::ReturnValue:
  case Op::Kill:
  case Op::Unreachable:
  case Op::TerminateInvocation:
  case Op::TerminateRayKHR:
  case Op::IgnoreIntersectionKHR:
  case Op::TerminateRayNV:
  case Op::IgnoreIntersectionNV:
  case Op::EmitMeshTasksEXT:
  case Op::AbortKHR:
    return true;
  default:
    return false;
  }
}
auto Module::control_flow() const -> Result<ControlFlow, Error> {
  ControlFlow cfg;
  Option<usize> function, block;
  for (const auto handle : ordered_instructions()) {
    const auto &i = instructions_[handle];
    if (i.op == Op::Function) {
      Function f;
      f.id = i.result;
      f.instruction = handle;
      function = Some(cfg.functions_.len());
      (void)cfg.function_indices_.insert(u32(f.id), *function);
      cfg.functions_.push(rstd::move(f));
      block = None<usize>();
    }
    if (function.is_none())
      continue;
    auto &f = cfg.functions_[*function];
    f.instructions.push(usize(handle));
    if (i.op == Op::FunctionParameter)
      f.parameters.push(usize(handle));
    if (i.op == Op::FunctionCall)
      f.calls.push(usize(handle));
    if (i.op == Op::FunctionEnd) {
      f.end = handle;
      function = block = None<usize>();
      continue;
    }
    if (i.op == Op::Label) {
      BasicBlock b;
      b.id = i.result;
      b.function = f.id;
      b.label = handle;
      block = Some(cfg.blocks_.len());
      (void)cfg.block_indices_.insert(u32(b.id), *block);
      f.blocks.push(Word(b.id));
      cfg.blocks_.push(rstd::move(b));
    }
    if (block.is_none())
      continue;
    auto &b = cfg.blocks_[*block];
    if (b.terminator.is_some())
      return Err(Error{ErrorKind::InvalidOperand, i.offset});
    b.instructions.push(usize(handle));
    if (i.op == Op::LoopMerge || i.op == Op::SelectionMerge) {
      b.merge = i.value(1);
      if (i.op == Op::LoopMerge)
        b.continue_target = i.value(2);
    }
    if (!block_terminator(i.op))
      continue;
    b.terminator = Some(usize(handle));
    if (i.op == Op::Branch || i.op == Op::BranchConditional ||
        i.op == Op::Switch) {
      const usize first = i.op == Op::Branch ? usize(0) : usize(1);
      rstd::collections::BTreeMap<u32, bool> seen;
      for (usize p = first; p < i.ids.len(); ++p) {
        const Word target = i.ids[p];
        if (seen.insert(u32(target), true).is_none())
          b.successors.push(Word(target));
      }
    }
  }
  for (const auto &b : cfg.blocks_) {
    if (b.terminator.is_none())
      return Err(
          Error{ErrorKind::InvalidOperand, instructions_[b.label].offset});
    for (const auto target : b.successors) {
      const auto found = cfg.block_indices_.get(u32(target));
      if (found.is_none() || cfg.blocks_[**found].function != b.function)
        return Err(Error{ErrorKind::InvalidId, instructions_[b.label].offset});
      cfg.blocks_[**found].predecessors.push(Word(b.id));
    }
    for (const Word target : array<Word, 2>{b.merge, b.continue_target}) {
      if (!target)
        continue;
      const auto *target_block = cfg.block(target);
      if (!target_block || target_block->function != b.function)
        return Err(Error{ErrorKind::InvalidId, instructions_[b.label].offset});
    }
  }
  return Ok(rstd::move(cfg));
}
