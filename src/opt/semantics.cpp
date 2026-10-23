module spirvto;
import :opt.support;
import :opt.semantics;
import rstd;

using namespace rstd::prelude;
using spirvto::spv::Op;

namespace spirvto {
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

auto replaceable(const Module &module, const Instruction &instruction, Word id)
    -> bool {
  auto *replacement = module.definition(id);
  return id != instruction.result && replacement &&
         replacement->type == instruction.type &&
         !module.has_annotations(instruction.result) &&
         !module.has_annotations(id);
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
  if (!definition || module.has_annotations(id))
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
