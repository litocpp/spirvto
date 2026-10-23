module spirvto;
import :builder;
import :opt.simplify.bitcast;
import :opt.semantics;
import rstd;

using namespace rstd::prelude;
using spirvto::spv::Op;

namespace spirvto {
auto scalar_numeric_width(const Module &module, Word type) -> Word {
  auto *definition = module.definition(type);
  if (!definition || !can_rewrite_result(module, type) ||
      !((definition->op == Op::TypeInt && definition->count == 4) ||
        (definition->op == Op::TypeFloat && definition->count == 3)))
    return 0;
  return definition->value(2);
}

auto rewrite_bitcast(const Module &module, const Instruction &instruction)
    -> Option<InstructionData> {
  if (instruction.op != Op::Bitcast || instruction.count != 4)
    return None();
  auto width = scalar_numeric_width(module, instruction.type);
  auto *source = module.definition(instruction.value(3));
  if (!width || !source || source->op == Op::Undef ||
      !can_rewrite_result(module, source->result) ||
      scalar_numeric_width(module, source->type) != width)
    return None();
  if (source->type == instruction.type)
    return Some(InstructionData{
        Op::CopyObject,
        words(instruction.type, instruction.result, source->result)});
  if (source->op != Op::Bitcast || source->count != 4)
    return None();
  auto *original = module.definition(source->value(3));
  if (!original || original->op == Op::Undef ||
      !can_rewrite_result(module, original->result) ||
      scalar_numeric_width(module, original->type) != width)
    return None();
  return Some(InstructionData{
      original->type == instruction.type ? Op::CopyObject : Op::Bitcast,
      words(instruction.type, instruction.result, original->result)});
}

} // namespace spirvto
