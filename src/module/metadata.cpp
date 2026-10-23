module spirvto;
import :module.metadata;
import rstd;

using namespace rstd::prelude;
using namespace rstd::literals;
using namespace spirvto;
using spv::Op;

void Module::record_extended_set(Word id, ref<str> name) {
  auto set = ExtendedInstructionSet::Unknown;
  if (name == "GLSL.std.450"_str)
    set = ExtendedInstructionSet::Glsl450;
  else if (name == "OpenCL.std"_str)
    set = ExtendedInstructionSet::OpenCL100;
  else if (name == "NonSemantic.AuxData"_str)
    set = ExtendedInstructionSet::NonSemanticAuxData;
  else if (name.starts_with("NonSemantic."_str))
    set = ExtendedInstructionSet::NonSemantic;
  (void)extended_sets_.insert(u32(id), set);
}

auto Module::extended_instruction_set(Word id) const -> ExtendedInstructionSet {
  const auto *imported = definition(id);
  if (!imported || imported->op != Op::ExtInstImport)
    return ExtendedInstructionSet::Unknown;
  const auto set = extended_sets_.get(u32(id));
  return set.is_some() ? **set : ExtendedInstructionSet::Unknown;
}

auto Module::is_annotation(usize handle) const -> bool {
  const auto *i = instruction(handle);
  if (!i)
    return false;
  switch (i->op) {
  case Op::Name:
  case Op::MemberName:
  case Op::Line:
  case Op::Source:
  case Op::Decorate:
  case Op::MemberDecorate:
  case Op::GroupDecorate:
  case Op::GroupMemberDecorate:
  case Op::DecorateId:
  case Op::DecorateString:
  case Op::MemberDecorateString:
  case Op::EntryPoint:
  case Op::ExecutionMode:
  case Op::ExecutionModeId:
    return true;
  case Op::ExtInst:
  case Op::ExtInstWithForwardRefsKHR: {
    auto set = i->count > 3 ? extended_instruction_set(i->value(3))
                            : ExtendedInstructionSet::Unknown;
    return set != ExtendedInstructionSet::Glsl450 &&
           set != ExtendedInstructionSet::OpenCL100;
  }
  default:
    return false;
  }
}

static auto known_result_decoration(const Instruction &i) -> bool {
  if (i.op != Op::Decorate || i.count < 3)
    return false;
  switch (spv::Decoration(i.value(2))) {
  case spv::Decoration::RelaxedPrecision:
  case spv::Decoration::NoContraction:
  case spv::Decoration::NoSignedWrap:
  case spv::Decoration::NoUnsignedWrap:
  case spv::Decoration::SaturatedConversion:
    return i.count == 3;
  case spv::Decoration::FPRoundingMode:
  case spv::Decoration::FPFastMathMode:
    return i.count == 4;
  default:
    return false;
  }
}

auto Module::reference_kind(Use use) const -> ReferenceKind {
  const auto *i = instruction(use.instruction);
  if (!i)
    return ReferenceKind::Pinned;
  if (i->op == Op::Name && use.operand == 1)
    return ReferenceKind::Name;
  if (use.operand == 1 && known_result_decoration(*i))
    return ReferenceKind::ResultDecoration;
  return is_annotation(use.instruction) ? ReferenceKind::Pinned
                                        : ReferenceKind::Semantic;
}

auto Module::result_metadata(Word id) const -> ResultMetadata {
  ResultMetadata result;
  for (const auto &use : uses(id)) {
    switch (reference_kind(use)) {
    case ReferenceKind::Semantic:
      result.semantic_uses.push(Use(use));
      break;
    case ReferenceKind::Name:
      result.names.push(usize(use.instruction));
      break;
    case ReferenceKind::ResultDecoration: {
      const auto &i = *instruction(use.instruction);
      ResultDecoration decoration{
          use.instruction, spv::Decoration(i.value(2)), {}};
      for (Word p = 3; p < i.count; ++p)
        decoration.operands.push(Word(i.value(p)));
      result.decorations.push(rstd::move(decoration));
      break;
    }
    case ReferenceKind::Pinned:
      result.pinned_uses.push(Use(use));
      break;
    }
  }
  return result;
}

auto Module::has_pinned_references(Word id) const -> bool {
  if (!has_annotations(id))
    return false;
  for (const auto &use : uses(id))
    if (reference_kind(use) == ReferenceKind::Pinned)
      return true;
  return false;
}

auto Module::has_semantic_uses(Word id) const -> bool {
  if (!has_annotations(id))
    return !uses(id).is_empty();
  for (const auto &use : uses(id))
    if (reference_kind(use) == ReferenceKind::Semantic)
      return true;
  return false;
}

auto Module::same_result_metadata(Word left, Word right) const -> bool {
  if (!definition(left) || !definition(right))
    return false;
  if (!has_annotations(left) && !has_annotations(right))
    return true;
  auto a = result_metadata(left), b = result_metadata(right);
  if (!a.pinned_uses.is_empty() || !b.pinned_uses.is_empty() ||
      a.decorations.len() != b.decorations.len())
    return false;
  for (const auto &decoration : a.decorations) {
    usize left_count{}, right_count{};
    for (const auto &other : a.decorations)
      if (decoration.kind == other.kind &&
          decoration.operands == other.operands)
        ++left_count;
    for (const auto &other : b.decorations)
      if (decoration.kind == other.kind &&
          decoration.operands == other.operands)
        ++right_count;
    if (left_count != right_count)
      return false;
  }
  return true;
}

auto Module::erase_result(usize handle) -> Result<bool, Error> {
  const auto *i = instruction(handle);
  if (!i || !i->result || !i->type)
    return Err(Error{ErrorKind::InvalidRewrite, i ? i->offset : 0});
  if (!has_annotations(i->result))
    return erase(handle);
  auto metadata = result_metadata(i->result);
  if (!metadata.semantic_uses.is_empty() || !metadata.pinned_uses.is_empty())
    return Err(Error{ErrorKind::ReferencedId, i->offset});
  for (const auto name : metadata.names)
    (void)erase(name);
  for (const auto &decoration : metadata.decorations)
    (void)erase(decoration.instruction);
  return erase(handle);
}

auto Module::replace_result(usize handle, Word replacement)
    -> Result<bool, Error> {
  const auto *i = instruction(handle);
  const auto *target = definition(replacement);
  if (!i || !i->result || !i->type || !target || i->type != target->type ||
      !same_result_metadata(i->result, replacement))
    return Err(Error{ErrorKind::InvalidRewrite, i ? i->offset : 0});
  if (i->result == replacement)
    return Ok(false);
  const auto id = i->result;
  for (const auto operand : target->ids)
    if (operand == id)
      return Err(Error{ErrorKind::InvalidRewrite, i->offset});
  if (!has_annotations(id)) {
    (void)replace_all_uses(id, replacement);
    return erase(handle);
  }
  auto metadata = result_metadata(id);
  for (const auto name : metadata.names)
    (void)erase(name);
  for (const auto &decoration : metadata.decorations)
    (void)erase(decoration.instruction);
  (void)replace_all_uses(id, replacement);
  return erase(handle);
}
