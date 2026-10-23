module;
#include <rstd/macro.hpp>
module spirvto;
import :opt.inlining;
import rstd;

using namespace rstd::prelude;
using namespace rstd::literals;
using rstd::collections::BTreeMap;
using spirvto::spv::Op;

namespace spirvto {
static auto inline_contains(slice<Word> values, Word value) -> bool {
  for (auto candidate : values)
    if (candidate == value)
      return true;
  return false;
}

static auto inline_recursive(const Module &module, const ControlFlow &flow,
                             Word start) -> bool {
  Vec<Word> visited, pending;
  pending.push(Word(start));
  while (!pending.is_empty()) {
    auto current = pending.pop().unwrap();
    if (inline_contains(visited.as_slice(), current))
      continue;
    visited.push(Word(current));
    const auto *function = flow.function(current);
    if (!function)
      continue;
    for (auto handle : function->calls) {
      auto target = module.instruction(handle)->value(3);
      if (target == start)
        return true;
      pending.push(Word(target));
    }
  }
  return false;
}

static auto inline_reaches(const ControlFlow &flow, Word from, Word target,
                           Word stop, Word stop2 = 0) -> bool {
  Vec<Word> visited, pending;
  pending.push(Word(from));
  while (!pending.is_empty()) {
    auto current = pending.pop().unwrap();
    if (current == stop || current == stop2 ||
        inline_contains(visited.as_slice(), current))
      continue;
    if (current == target)
      return true;
    visited.push(Word(current));
    const auto *block = flow.block(current);
    if (block)
      for (auto successor : block->successors)
        pending.push(Word(successor));
  }
  return false;
}

static auto inline_annotation(Op op) -> bool {
  return op == Op::Name || op == Op::Decorate || op == Op::DecorateId ||
         op == Op::DecorateString;
}

static auto inline_metadata(const Module &module, const Function &callee,
                            slice<usize> body, Vec<usize> &annotations)
    -> bool {
  for (auto parameter : callee.parameters)
    if (module.has_annotations(module.instruction(parameter)->result))
      return false;
  for (const auto &use : module.uses(callee.id)) {
    const auto &user = *module.instruction(use.instruction);
    if (user.op != Op::FunctionCall && user.op != Op::Name)
      return false;
  }
  for (auto handle : body) {
    const auto &instruction = *module.instruction(handle);
    if (!instruction.result)
      continue;
    for (const auto &use : module.uses(instruction.result)) {
      const auto &user = *module.instruction(use.instruction);
      if (user.function == callee.id)
        continue;
      if (!inline_annotation(user.op) || use.operand != 1)
        return false;
      bool present = false;
      for (auto existing : annotations)
        present |= existing == use.instruction;
      if (!present)
        annotations.push(usize(use.instruction));
    }
  }
  return true;
}

static auto inline_call_metadata(const Module &module, const Instruction &call)
    -> bool {
  for (const auto &use : module.uses(call.result)) {
    const auto &user = *module.instruction(use.instruction);
    if (user.function)
      continue;
    if (user.op == Op::Name)
      continue;
    if (user.op != Op::Decorate || use.operand != 1 || user.count != 3 ||
        user.value(2) != Word(spv::Decoration::RelaxedPrecision))
      return false;
  }
  return true;
}

static auto inline_body(const Module &module, const ControlFlow &flow,
                        const Function &callee, Vec<usize> &body,
                        InlineReport &report) -> bool {
  const auto *entry = flow.block(callee.blocks[usize(0)]);
  if (!entry->predecessors.is_empty()) {
    ++report.skipped_control_flow;
    return false;
  }
  Word returns = 0;
  for (auto block_id : callee.blocks) {
    const auto *block = flow.block(block_id);
    if (!block->terminator.is_some()) {
      ++report.skipped_control_flow;
      return false;
    }
    if (block->merge &&
        !inline_reaches(flow, block->merge,
                        callee.blocks[callee.blocks.len() - usize(1)],
                        block->id)) {
      ++report.skipped_control_flow;
      return false;
    }
    if (block->continue_target &&
        inline_reaches(flow, block->id,
                       callee.blocks[callee.blocks.len() - usize(1)],
                       block->merge)) {
      ++report.skipped_control_flow;
      return false;
    }
    const auto &terminator = *module.instruction(*block->terminator);
    if (terminator.op == Op::ReturnValue || terminator.op == Op::Return) {
      ++returns;
      if (block_id != callee.blocks[callee.blocks.len() - usize(1)]) {
        ++report.skipped_control_flow;
        return false;
      }
    } else if (terminator.op != Op::Branch &&
               terminator.op != Op::BranchConditional &&
               terminator.op != Op::Switch) {
      ++report.skipped_control_flow;
      return false;
    }
  }
  if (returns != 1) {
    ++report.skipped_control_flow;
    return false;
  }
  for (auto handle : callee.instructions) {
    const auto &instruction = *module.instruction(handle);
    if (instruction.op == Op::Function ||
        instruction.op == Op::FunctionParameter ||
        instruction.op == Op::FunctionEnd)
      continue;
    if (!instruction.block) {
      ++report.skipped_metadata;
      return false;
    }
    if (instruction.op == Op::Variable ||
        instruction.op == Op::UntypedVariableKHR ||
        instruction.op == Op::VariableLengthArrayINTEL ||
        instruction.op == Op::UntypedVariableLengthArrayINTEL ||
        instruction.op == Op::SaveMemoryINTEL ||
        instruction.op == Op::RestoreMemoryINTEL ||
        instruction.op == Op::SampledImage || instruction.op == Op::Image ||
        instruction.op == Op::ExtInst ||
        instruction.op == Op::ExtInstWithForwardRefsKHR) {
      ++report.skipped_unsupported;
      return false;
    }
    if (instruction.op == Op::Line || instruction.op == Op::NoLine) {
      ++report.skipped_metadata;
      return false;
    }
    body.push(usize(handle));
  }
  return true;
}

static auto inline_replacement(slice<IdReplacement> replacements, Word id)
    -> Word {
  for (const auto &replacement : replacements)
    if (replacement.from == id)
      return replacement.to;
  return id;
}

static auto inline_direct(const Module &module, const Function &callee)
    -> bool {
  return callee.blocks.len() == usize(1) && callee.calls.is_empty() &&
         !module.has_annotations(callee.blocks[usize(0)]);
}

static auto inline_call(Module &module, const ControlFlow &flow, usize handle,
                        InlineOptions options, InlineReport &report,
                        ModuleEdit *batch = nullptr) -> Result<bool, Error> {
  const auto &call = *module.instruction(handle);
  const auto *callee = flow.function(call.value(3));
  if (!callee || callee->blocks.is_empty()) {
    ++report.skipped_external;
    return Ok(false);
  }
  const auto &function = *module.instruction(callee->instruction);
  if (function.value(3) & Word(spv::FunctionControl::DontInline)) {
    ++report.skipped_dont_inline;
    return Ok(false);
  }
  if (inline_recursive(module, flow, callee->id)) {
    ++report.skipped_recursive;
    return Ok(false);
  }
  const bool direct = inline_direct(module, *callee);
  const auto *caller = flow.block(call.block);
  if (!caller || (!direct && caller->merge)) {
    ++report.skipped_control_flow;
    return Ok(false);
  }
  if (!direct) {
    const auto *caller_function = flow.function(call.function);
    for (auto block_id : caller_function->blocks) {
      const auto *block = flow.block(block_id);
      if (block->continue_target &&
          inline_reaches(flow, block->continue_target, caller->id, block->id,
                         block->merge)) {
        ++report.skipped_control_flow;
        return Ok(false);
      }
    }
    for (auto current : caller->instructions) {
      auto op = module.instruction(current)->op;
      if (op == Op::SampledImage || op == Op::Image) {
        ++report.skipped_unsupported;
        return Ok(false);
      }
    }
  }
  if (function.type != call.type ||
      callee->parameters.len() != usize(call.count - 4)) {
    ++report.skipped_unsupported;
    return Ok(false);
  }
  for (usize p{}; p < callee->parameters.len(); ++p) {
    const auto *argument =
        module.definition(call.value(Word(p.to_primitive()) + 4));
    if (!argument ||
        argument->type != module.instruction(callee->parameters[p])->type) {
      ++report.skipped_unsupported;
      return Ok(false);
    }
  }
  Vec<usize> body, annotations;
  if (!inline_body(module, flow, *callee, body, report))
    return Ok(false);
  const auto &last = *module.instruction(body[body.len() - usize(1)]);
  bool returns_value = last.op == Op::ReturnValue;
  if ((!returns_value && !module.uses(call.result).is_empty()) ||
      !inline_call_metadata(module, call) ||
      !inline_metadata(module, *callee, body.as_slice(), annotations)) {
    ++report.skipped_metadata;
    return Ok(false);
  }
  const auto *return_type = module.definition(call.type);
  if (!return_type || (returns_value == (return_type->op == Op::TypeVoid))) {
    ++report.skipped_unsupported;
    return Ok(false);
  }
  const auto body_count = body.len().to_primitive();
  const auto growth = body_count + annotations.len().to_primitive() -
                      (direct ? 2u : Word(!returns_value));
  if (!options.max_growth || body_count > options.max_callee_instructions ||
      report.calls_inlined >= options.max_calls ||
      growth > options.max_growth - report.instructions_added) {
    ++report.skipped_budget;
    return Ok(false);
  }

  auto owned_edit = module.edit();
  auto &edit = batch ? *batch : owned_edit;
  Vec<IdReplacement> replacements;
  for (usize p{}; p < callee->parameters.len(); ++p)
    replacements.push(
        IdReplacement{module.instruction(callee->parameters[p])->result,
                      call.value(Word(p.to_primitive()) + 4)});
  for (auto current : body) {
    const auto &instruction = *module.instruction(current);
    auto result = instruction.result;
    if (result && (!direct || instruction.op != Op::Label))
      replacements.push(IdReplacement{result, rstd_try(edit.next_id())});
  }
  InstructionRemap remap(replacements.as_slice());
  auto entry =
      inline_replacement(replacements.as_slice(), callee->blocks[usize(0)]);
  auto exit = inline_replacement(
      replacements.as_slice(), callee->blocks[callee->blocks.len() - usize(1)]);
  if (!direct)
    rstd_try(edit.insert_before(handle, InstructionData::branch(entry)));
  for (auto current : body) {
    const auto &instruction = *module.instruction(current);
    if (instruction.op == Op::Return || instruction.op == Op::ReturnValue ||
        (direct && instruction.op == Op::Label))
      continue;
    rstd_try(edit.insert_before(
        handle, rstd_try(module.clone_instruction(current, remap))));
  }
  if (returns_value) {
    InstructionData copy{Op::CopyObject, {}};
    copy.operands.push(Word(call.type));
    copy.operands.push(Word(call.result));
    copy.operands.push(
        inline_replacement(replacements.as_slice(), last.value(1)));
    rstd_try(edit.replace(handle, rstd::move(copy)));
  } else
    rstd_try(edit.erase(handle));

  for (auto annotation : annotations)
    rstd_try(edit.insert_before(
        annotation, rstd_try(module.clone_instruction(annotation, remap))));
  if (!direct)
    for (auto successor : caller->successors) {
      const auto *block = flow.block(successor);
      for (auto current : block->instructions) {
        const auto &instruction = *module.instruction(current);
        if (instruction.op != Op::Phi)
          continue;
        auto incoming = rstd_try(module.phi_incoming(current));
        for (auto &edge : incoming)
          if (edge.parent == caller->id)
            edge.parent = exit;
        rstd_try(edit.replace(
            current, InstructionData::phi(instruction.type, instruction.result,
                                          incoming.as_slice())));
      }
    }
  if (!batch)
    rstd_try(edit.commit());
  ++report.calls_inlined;
  report.direct_calls += Word(direct);
  report.instructions_added += Word(growth);
  return Ok(true);
}

auto inline_functions(Module &module, InlineOptions options)
    -> Result<InlineReport, Error> {
  InlineReport report;
  if (module.has_extension("SPV_KHR_maximal_reconvergence"_str)) {
    for (const auto &instruction : module.instructions())
      if (!instruction.erased && instruction.op == Op::FunctionCall)
        ++report.skipped_control_flow;
    return Ok(report);
  }
  BTreeMap<u32, bool> attempted;
  while (true) {
    auto flow = rstd_try(module.control_flow());
    auto edit = module.edit();
    bool changed = false;
    // Leaf bodies cannot change while their call sites are edited in this
    // batch.
    for (const auto &function : flow.functions()) {
      for (auto handle : function.calls) {
        const auto &call = *module.instruction(handle);
        auto *callee = flow.function(call.value(3));
        if (!callee || !inline_direct(module, *callee) ||
            attempted.contains_key(u32(call.result)))
          continue;
        (void)attempted.insert(u32(call.result), true);
        changed |=
            rstd_try(inline_call(module, flow, handle, options, report, &edit));
      }
    }
    if (changed) {
      rstd_try(edit.commit());
      continue;
    }
    for (const auto &function : flow.functions()) {
      for (auto handle : function.calls) {
        auto result = module.instruction(handle)->result;
        if (attempted.contains_key(u32(result)))
          continue;
        (void)attempted.insert(u32(result), true);
        if (rstd_try(inline_call(module, flow, handle, options, report))) {
          changed = true;
          break;
        }
      }
      if (changed)
        break;
    }
    if (!changed)
      break;
  }
  return Ok(report);
}
} // namespace spirvto
