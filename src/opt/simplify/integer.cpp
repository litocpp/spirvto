module;
#include <rstd/macro.hpp>
module spirvto;
import :builder;
import :opt.support;
import :opt.semantics;
import :opt.simplify.integer;
import rstd;

using namespace rstd::prelude;
using spirvto::spv::Op;

namespace spirvto {
auto folded_constant(Module &module, Word type, IntegerShape shape,
                     uint64_t bits) -> Result<Option<FoldResult>, Error> {
  auto result = rstd_try(
      module.constant(type, bits & integer_mask(shape.width), shape.width));
  return Ok(Some(FoldResult{result, FoldKind::Integer}));
}

auto signed_magnitude(uint64_t bits, Word width) -> uint64_t {
  if (bits & (uint64_t(1) << (width - 1)))
    return (uint64_t(0) - bits) & integer_mask(width);
  return bits;
}

auto evaluate_binary(Op op, uint64_t a, uint64_t b, Word width)
    -> Option<uint64_t> {
  const auto mask = integer_mask(width);
  const auto sign = uint64_t(1) << (width - 1);
  const bool negative_a = (a & sign) != 0;
  const bool negative_b = (b & sign) != 0;
  switch (op) {
  case Op::IAdd:
    return Some((a + b) & mask);
  case Op::ISub:
    return Some((a - b) & mask);
  case Op::IMul:
    return Some((a * b) & mask);
  case Op::UDiv:
    return b ? Some(a / b) : None();
  case Op::UMod:
    return b ? Some(a % b) : None();
  case Op::SDiv:
  case Op::SRem:
  case Op::SMod: {
    // Signed arithmetic stays in unsigned bit patterns, including INT64_MIN.
    if (b == 0 || (a == sign && b == mask))
      return None();
    auto left = signed_magnitude(a, width);
    auto right = signed_magnitude(b, width);
    if (op == Op::SDiv) {
      auto quotient = left / right;
      if (negative_a != negative_b)
        quotient = uint64_t(0) - quotient;
      return Some(quotient & mask);
    }
    auto remainder = left % right;
    if (negative_a)
      remainder = uint64_t(0) - remainder;
    if (op == Op::SMod && remainder && negative_a != negative_b)
      remainder += b;
    return Some(remainder & mask);
  }
  case Op::ShiftRightLogical:
    return b < width ? Some(a >> b) : None();
  case Op::ShiftRightArithmetic:
    if (b >= width)
      return None();
    if (!b)
      return Some(a);
    return Some((a >> b) | (negative_a ? mask ^ (mask >> b) : 0));
  case Op::ShiftLeftLogical:
    return b < width ? Some((a << b) & mask) : None();
  case Op::BitwiseOr:
    return Some(a | b);
  case Op::BitwiseXor:
    return Some(a ^ b);
  case Op::BitwiseAnd:
    return Some(a & b);
  case Op::LogicalEqual:
  case Op::IEqual:
    return Some(uint64_t(a == b));
  case Op::LogicalNotEqual:
  case Op::INotEqual:
    return Some(uint64_t(a != b));
  case Op::LogicalOr:
    return Some(uint64_t(a || b));
  case Op::LogicalAnd:
    return Some(uint64_t(a && b));
  case Op::UGreaterThan:
    return Some(uint64_t(a > b));
  case Op::UGreaterThanEqual:
    return Some(uint64_t(a >= b));
  case Op::ULessThan:
    return Some(uint64_t(a < b));
  case Op::ULessThanEqual:
    return Some(uint64_t(a <= b));
  case Op::SGreaterThan:
    return Some(uint64_t((a ^ sign) > (b ^ sign)));
  case Op::SGreaterThanEqual:
    return Some(uint64_t((a ^ sign) >= (b ^ sign)));
  case Op::SLessThan:
    return Some(uint64_t((a ^ sign) < (b ^ sign)));
  case Op::SLessThanEqual:
    return Some(uint64_t((a ^ sign) <= (b ^ sign)));
  default:
    return None();
  }
}

auto fold_integer(Module &module, const Instruction &instruction)
    -> Result<Option<FoldResult>, Error> {
  auto shape = integer_shape(module, instruction.type);
  if (shape.is_none() || instruction.count < 4)
    return Ok(None());
  const auto type = instruction.type;
  const auto op = instruction.op;
  auto left_id = instruction.value(3);
  auto *left_definition = module.definition(left_id);
  if (!left_definition)
    return Ok(None());
  auto left_shape = integer_shape(module, left_definition->type);
  if (left_shape.is_none())
    return Ok(None());
  auto left = integer_value(module, left_id);
  if (instruction.count == 4) {
    if (left.is_none())
      return Ok(None());
    auto bits = left->bits;
    switch (op) {
    case Op::UConvert:
    case Op::SConvert:
      if (shape->boolean || left->shape.boolean)
        return Ok(None());
      if (op == Op::SConvert &&
          (bits & (uint64_t(1) << (left->shape.width - 1))))
        bits |= ~integer_mask(left->shape.width);
      return folded_constant(module, type, *shape, bits);
    case Op::SNegate:
    case Op::Not:
    case Op::BitCount:
    case Op::BitReverse:
      if (shape->boolean || left->type != type)
        return Ok(None());
      if (op == Op::SNegate)
        bits = uint64_t(0) - bits;
      else if (op == Op::Not)
        bits = ~bits;
      else if (op == Op::BitCount) {
        uint64_t count = 0;
        while (bits) {
          bits &= bits - 1;
          ++count;
        }
        bits = count;
      } else {
        uint64_t reversed = 0;
        for (Word position = 0; position < shape->width; ++position) {
          reversed = (reversed << 1) | (bits & 1);
          bits >>= 1;
        }
        bits = reversed;
      }
      return folded_constant(module, type, *shape, bits);
    case Op::LogicalNot:
      if (!shape->boolean || left->type != type)
        return Ok(None());
      return folded_constant(module, type, *shape, !bits);
    default:
      return Ok(None());
    }
  }
  if (instruction.count != 5)
    return Ok(None());
  auto right_id = instruction.value(4);
  auto *right_definition = module.definition(right_id);
  if (!right_definition)
    return Ok(None());
  auto right_shape = integer_shape(module, right_definition->type);
  if (right_shape.is_none())
    return Ok(None());
  bool shift = op == Op::ShiftLeftLogical || op == Op::ShiftRightLogical ||
               op == Op::ShiftRightArithmetic;
  bool logical = op == Op::LogicalEqual || op == Op::LogicalNotEqual ||
                 op == Op::LogicalOr || op == Op::LogicalAnd;
  bool comparison = op == Op::IEqual || op == Op::INotEqual ||
                    op == Op::UGreaterThan || op == Op::SGreaterThan ||
                    op == Op::UGreaterThanEqual ||
                    op == Op::SGreaterThanEqual || op == Op::ULessThan ||
                    op == Op::SLessThan || op == Op::ULessThanEqual ||
                    op == Op::SLessThanEqual;
  if (logical) {
    if (!shape->boolean || left_definition->type != type ||
        right_definition->type != type)
      return Ok(None());
  } else {
    if (left_shape->boolean || right_shape->boolean ||
        (comparison ? !shape->boolean : type != left_definition->type) ||
        (!shift && left_definition->type != right_definition->type))
      return Ok(None());
  }
  auto right = integer_value(module, right_id);
  if (left.is_some() && right.is_some()) {
    auto folded =
        evaluate_binary(op, left->bits, right->bits, left_shape->width);
    if (folded.is_some())
      return folded_constant(module, type, *shape, *folded);
    return Ok(None());
  }

  auto existing = [&](Word id) -> Option<FoldResult> {
    if (replaceable(module, instruction, id))
      return Some(FoldResult{id, FoldKind::Integer});
    return None();
  };
  if (right.is_some()) {
    auto bits = right->bits;
    if ((bits == 0 &&
         (op == Op::IAdd || op == Op::ISub || op == Op::BitwiseOr ||
          op == Op::BitwiseXor || shift || op == Op::LogicalOr)) ||
        (bits == 1 && (op == Op::IMul || op == Op::UDiv || op == Op::SDiv ||
                       op == Op::LogicalAnd)) ||
        (bits == integer_mask(shape->width) && op == Op::BitwiseAnd))
      return Ok(existing(left_id));
    if ((bits == 0 &&
         (op == Op::IMul || op == Op::BitwiseAnd || op == Op::LogicalAnd)) ||
        (bits == 1 && (op == Op::UMod || op == Op::SRem || op == Op::SMod)))
      return folded_constant(module, type, *shape, 0);
    if ((bits == integer_mask(shape->width) && op == Op::BitwiseOr) ||
        (bits == 1 && op == Op::LogicalOr))
      return folded_constant(module, type, *shape, bits);
  }
  if (left.is_some()) {
    auto bits = left->bits;
    if ((bits == 0 && (op == Op::IAdd || op == Op::BitwiseOr ||
                       op == Op::BitwiseXor || op == Op::LogicalOr)) ||
        (bits == 1 && (op == Op::IMul || op == Op::LogicalAnd)) ||
        (bits == integer_mask(shape->width) && op == Op::BitwiseAnd))
      return Ok(existing(right_id));
    if (bits == 0 &&
        (op == Op::IMul || op == Op::BitwiseAnd || op == Op::LogicalAnd))
      return folded_constant(module, type, *shape, 0);
    if ((bits == integer_mask(shape->width) && op == Op::BitwiseOr) ||
        (bits == 1 && op == Op::LogicalOr))
      return folded_constant(module, type, *shape, bits);
  }
  return Ok(None());
}

auto rewrite_integer(Module &module, const Instruction &instruction)
    -> Result<Option<InstructionData>, Error> {
  if (instruction.op != Op::IMul || instruction.count != 5)
    return Ok(None());
  auto shape = integer_shape(module, instruction.type);
  if (shape.is_none() || shape->boolean || shape->width != 32)
    return Ok(None());
  for (Word position = 3; position <= 4; ++position) {
    auto *constant = module.definition(instruction.value(position));
    auto *other = module.definition(instruction.value(7 - position));
    if (!constant || constant->op != Op::Constant || !other ||
        other->op == Op::Undef || other->type != instruction.type ||
        constant->type != instruction.type)
      continue;
    auto value = integer_value(module, constant->result);
    if (value.is_none() || !value->bits || (value->bits & (value->bits - 1)))
      continue;
    Word shift = 0;
    for (auto bits = value->bits; bits > 1; bits >>= 1)
      ++shift;
    auto type = instruction.type;
    auto result = instruction.result;
    auto input = other->result;
    auto amount = rstd_try(module.constant(type, shift, 32));
    return Ok(Some(InstructionData{Op::ShiftLeftLogical,
                                   words(type, result, input, amount)}));
  }
  return Ok(None());
}
} // namespace spirvto
