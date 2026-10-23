module;
#include <rstd/macro.hpp>
module spirvto;
import :opt.support;
import :opt.semantics;
import rstd;

using namespace rstd::prelude;
using spirvto::spv::Op;

namespace spirvto {
auto has_non_name_annotations(const Module &module, Word id) -> bool {
  if (!module.has_annotations(id))
    return false;
  for (const auto &use : module.uses(id)) {
    auto *user = module.instruction(use.instruction);
    if (user && user->op != Op::Name && module.is_annotation(use.instruction))
      return true;
  }
  return false;
}

auto erase_names(const Module &module, ModuleEdit &edit, Word id)
    -> Result<bool, Error> {
  bool changed = false;
  for (const auto &use : module.uses(id)) {
    auto *user = module.instruction(use.instruction);
    if (user && user->op == Op::Name)
      changed |= rstd_try(edit.erase(use.instruction));
  }
  return Ok(changed);
}

auto locally_pure(Op op) -> bool {
  switch (op) {
  case Op::CopyObject:
  case Op::CompositeConstruct:
  case Op::CompositeExtract:
  case Op::CompositeInsert:
  case Op::VectorExtractDynamic:
  case Op::VectorInsertDynamic:
  case Op::VectorShuffle:
  case Op::UConvert:
  case Op::SConvert:
  case Op::SNegate:
  case Op::IAdd:
  case Op::ISub:
  case Op::IMul:
  case Op::UDiv:
  case Op::SDiv:
  case Op::UMod:
  case Op::SRem:
  case Op::SMod:
  case Op::LogicalEqual:
  case Op::LogicalNotEqual:
  case Op::LogicalOr:
  case Op::LogicalAnd:
  case Op::LogicalNot:
  case Op::Select:
  case Op::IEqual:
  case Op::INotEqual:
  case Op::UGreaterThan:
  case Op::SGreaterThan:
  case Op::UGreaterThanEqual:
  case Op::SGreaterThanEqual:
  case Op::ULessThan:
  case Op::SLessThan:
  case Op::ULessThanEqual:
  case Op::SLessThanEqual:
  case Op::ShiftRightLogical:
  case Op::ShiftRightArithmetic:
  case Op::ShiftLeftLogical:
  case Op::BitwiseOr:
  case Op::BitwiseXor:
  case Op::BitwiseAnd:
  case Op::Not:
  case Op::BitReverse:
  case Op::BitCount:
    return true;
  default:
    return false;
  }
}

static auto numeric_width(const Module &module, Word type) -> Word {
  const auto *i = module.definition(type);
  if (!i)
    return 0;
  if ((i->op == Op::TypeInt || i->op == Op::TypeFloat) && i->count >= 3)
    return i->value(2);
  if (i->op == Op::TypeVector && i->count == 4) {
    const auto *element = module.definition(i->value(2));
    if (element && (element->op == Op::TypeInt || element->op == Op::TypeFloat))
      return element->value(2) * i->value(3);
  }
  return 0;
}

static auto value_operation(const Module &module, const Instruction &i)
    -> bool {
  if (locally_pure(i.op))
    return true;
  switch (i.op) {
  case Op::Bitcast: {
    const auto *input = i.count == 4 ? module.definition(i.value(3)) : nullptr;
    auto width = numeric_width(module, i.type);
    return input && width && width == numeric_width(module, input->type);
  }
  case Op::FNegate:
  case Op::FAdd:
  case Op::FSub:
  case Op::FMul:
  case Op::FDiv:
  case Op::FRem:
  case Op::FMod:
  case Op::ConvertFToU:
  case Op::ConvertFToS:
  case Op::ConvertSToF:
  case Op::ConvertUToF:
  case Op::FConvert:
  case Op::IsNan:
  case Op::IsInf:
  case Op::IsFinite:
  case Op::IsNormal:
  case Op::SignBitSet:
  case Op::LessOrGreater:
  case Op::Ordered:
  case Op::Unordered:
  case Op::FOrdEqual:
  case Op::FUnordEqual:
  case Op::FOrdNotEqual:
  case Op::FUnordNotEqual:
  case Op::FOrdLessThan:
  case Op::FUnordLessThan:
  case Op::FOrdGreaterThan:
  case Op::FUnordGreaterThan:
  case Op::FOrdLessThanEqual:
  case Op::FUnordLessThanEqual:
  case Op::FOrdGreaterThanEqual:
  case Op::FUnordGreaterThanEqual:
    return true;
  default:
    return false;
  }
}

auto can_eliminate_if_unused(const Module &module, const Instruction &i)
    -> bool {
  return i.result && i.type && value_operation(module, i) &&
         !module.has_pinned_references(i.result);
}

auto can_common(const Module &module, const Instruction &i) -> bool {
  return i.result && i.type && value_operation(module, i) &&
         !module.has_pinned_references(i.result);
}

auto can_rewrite_result(const Module &module, Word id) -> bool {
  if (!module.definition(id))
    return false;
  if (!module.has_annotations(id))
    return true;
  auto metadata = module.result_metadata(id);
  return metadata.pinned_uses.is_empty() && metadata.decorations.is_empty();
}

auto replaceable(const Module &module, const Instruction &instruction, Word id)
    -> bool {
  const auto *replacement = module.definition(id);
  return id != instruction.result && replacement &&
         replacement->type == instruction.type &&
         can_rewrite_result(module, instruction.result) &&
         can_rewrite_result(module, id);
}

auto integer_mask(Word width) -> uint64_t {
  return width == 64 ? ~uint64_t(0) : (uint64_t(1) << width) - 1;
}

auto integer_shape(const Module &module, Word type) -> Option<IntegerShape> {
  auto *definition = module.definition(type);
  if (!definition)
    return None();
  if (definition->op == Op::TypeBool)
    return Some(IntegerShape{1, true});
  if (definition->op != Op::TypeInt || definition->count != 4)
    return None();
  auto width = definition->value(2);
  if (width != 8 && width != 16 && width != 32 && width != 64)
    return None();
  return Some(IntegerShape{width, false});
}

auto integer_value(const Module &module, Word id) -> Option<IntegerValue> {
  auto *definition = module.definition(id);
  if (!definition || !can_rewrite_result(module, id))
    return None();
  auto shape = integer_shape(module, definition->type);
  if (shape.is_none())
    return None();
  uint64_t bits = 0;
  if (shape->boolean) {
    if (definition->op == Op::ConstantTrue)
      bits = 1;
    else if (definition->op != Op::ConstantFalse &&
             definition->op != Op::ConstantNull)
      return None();
  } else if (definition->op == Op::Constant) {
    if (definition->count != (shape->width == 64 ? 5u : 4u))
      return None();
    bits = definition->value(3);
    if (shape->width == 64)
      bits |= uint64_t(definition->value(4)) << 32;
    bits &= integer_mask(shape->width);
  } else if (definition->op != Op::ConstantNull) {
    return None();
  }
  return Some(IntegerValue{definition->type, *shape, bits});
}
} // namespace spirvto
