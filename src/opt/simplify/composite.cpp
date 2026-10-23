module spirvto;
import :builder;
import :opt.support;
import :opt.semantics;
import :opt.simplify.composite;
import rstd;

using namespace rstd::prelude;
using spirvto::spv::Op;

namespace spirvto {
auto composite_type(const Module &module, Word type, slice<Word> indices)
    -> Option<Word> {
  for (auto index : indices) {
    auto *definition = module.definition(type);
    if (!definition || !can_rewrite_result(module, type))
      return None();
    switch (definition->op) {
    case Op::TypeVector:
    case Op::TypeMatrix:
      if (definition->count != 4 || index >= definition->value(3))
        return None();
      type = definition->value(2);
      break;
    case Op::TypeArray: {
      if (definition->count != 4)
        return None();
      auto length = integer_value(module, definition->value(3));
      if (length.is_none() || length->shape.boolean || index >= length->bits)
        return None();
      type = definition->value(2);
      break;
    }
    case Op::TypeStruct:
      if (definition->count < 2 || index >= definition->count - 2)
        return None();
      type = definition->value(index + 2);
      break;
    default:
      return None();
    }
  }
  return Some(type);
}

auto composite_indices(const Instruction &instruction, Word start)
    -> Vec<Word> {
  Vec<Word> result;
  for (Word position = start; position < instruction.count; ++position)
    result.push(Word(instruction.value(position)));
  return result;
}

auto vector_length(const Module &module, Word type) -> Word {
  auto *definition = module.definition(type);
  return definition && definition->op == Op::TypeVector &&
                 definition->count == 4
             ? definition->value(3)
             : 0;
}

auto composite_component(const Module &module, Word value, Word component,
                         Word depth) -> Option<Word> {
  if (depth > 32)
    return None();
  auto *definition = module.definition(value);
  if (!definition || !can_rewrite_result(module, value) ||
      (definition->op != Op::CompositeConstruct &&
       definition->op != Op::ConstantComposite))
    return None();
  auto *type = module.definition(definition->type);
  if (!type)
    return None();
  if (type->op == Op::TypeVector) {
    if (type->count != 4 || component >= type->value(3))
      return None();
    Word offset = 0;
    for (Word position = 3; position < definition->count; ++position) {
      auto child = definition->value(position);
      auto *child_definition = module.definition(child);
      if (!child_definition)
        return None();
      if (child_definition->type == type->value(2)) {
        if (offset == component)
          return Some(child);
        ++offset;
        continue;
      }
      auto *child_type = module.definition(child_definition->type);
      if (!child_type || child_type->op != Op::TypeVector ||
          child_type->count != 4 || child_type->value(2) != type->value(2))
        return None();
      auto width = child_type->value(3);
      if (component >= offset && component - offset < width)
        return composite_component(module, child, component - offset,
                                   depth + 1);
      if (width > type->value(3) - offset)
        return None();
      offset += width;
    }
    return None();
  }
  if (type->op != Op::TypeStruct && type->op != Op::TypeArray &&
      type->op != Op::TypeMatrix)
    return None();
  if (component >= definition->count - 3)
    return None();
  return Some(definition->value(component + 3));
}

auto fold_composite(const Module &module, const Instruction &instruction)
    -> Option<FoldResult> {
  auto existing = [&](Word id, FoldKind kind =
                                   FoldKind::Composite) -> Option<FoldResult> {
    auto *definition = module.definition(id);
    if (definition && definition->op != Op::Undef &&
        replaceable(module, instruction, id))
      return Some(FoldResult{id, kind});
    return None();
  };
  if (instruction.op == Op::CopyObject && instruction.count == 4)
    return existing(instruction.value(3), FoldKind::Copy);
  if (instruction.op == Op::Select && instruction.count == 6) {
    auto condition = integer_value(module, instruction.value(3));
    if (condition.is_some() && condition->shape.boolean)
      return existing(instruction.value(condition->bits ? 4 : 5));
    if (instruction.value(4) == instruction.value(5))
      return existing(instruction.value(4));
    return None();
  }
  if (instruction.op == Op::CompositeExtract && instruction.count >= 5) {
    auto selected = instruction.value(3);
    auto *source = module.definition(selected);
    auto indices = composite_indices(instruction, 4);
    auto selected_type =
        source ? composite_type(module, source->type, indices.as_slice())
               : None<Word>();
    if (selected_type.is_none() || *selected_type != instruction.type)
      return None();
    if (source && source->op == Op::CompositeInsert &&
        source->count == instruction.count + 1 &&
        can_rewrite_result(module, selected)) {
      bool matches = true;
      for (Word position = 4; position < instruction.count; ++position)
        matches &= instruction.value(position) == source->value(position + 1);
      if (matches)
        return existing(source->value(3));
    }
    for (Word position = 4; position < instruction.count; ++position) {
      auto child =
          composite_component(module, selected, instruction.value(position), 0);
      if (child.is_none())
        return None();
      selected = *child;
    }
    return existing(selected);
  }
  if (instruction.op == Op::VectorExtractDynamic && instruction.count == 5) {
    auto index = integer_value(module, instruction.value(4));
    if (index.is_none() || index->shape.boolean || index->bits > 0xffffffffu)
      return None();
    auto child =
        composite_component(module, instruction.value(3), Word(index->bits), 0);
    return child.is_some() ? existing(*child) : None();
  }
  if (instruction.op == Op::VectorShuffle && instruction.count >= 6) {
    auto count = vector_length(module, instruction.type);
    auto *left = module.definition(instruction.value(3));
    auto *right = module.definition(instruction.value(4));
    if (!count || instruction.count - 5 != count || !left || !right)
      return None();
    auto left_count = vector_length(module, left->type);
    bool same_left = left->type == instruction.type;
    bool same_right = right->type == instruction.type;
    for (Word index = 0; index < count; ++index) {
      auto selector = instruction.value(index + 5);
      same_left &= selector == index;
      same_right &= selector == index + left_count;
    }
    if (same_left)
      return existing(instruction.value(3));
    if (same_right)
      return existing(instruction.value(4));
    return None();
  }
  if (instruction.op == Op::CompositeConstruct && instruction.count >= 4) {
    auto count = vector_length(module, instruction.type);
    if (!count || instruction.count - 3 != count)
      return None();
    Word composite = 0;
    for (Word index = 0; index < count; ++index) {
      auto *part = module.definition(instruction.value(index + 3));
      if (!part || !can_rewrite_result(module, part->result) ||
          part->op != Op::CompositeExtract || part->count != 5 ||
          part->value(4) != index || (index && part->value(3) != composite))
        return None();
      composite = part->value(3);
    }
    return existing(composite);
  }
  return None();
}

auto checked_shuffle(const Module &module, const Instruction &instruction)
    -> bool {
  if (instruction.op != Op::VectorShuffle || instruction.count < 6 ||
      !can_rewrite_result(module, instruction.result))
    return false;
  auto *output = module.definition(instruction.type);
  if (!output || output->op != Op::TypeVector || output->count != 4 ||
      instruction.count - 5 != output->value(3))
    return false;
  Word total = 0;
  for (Word position = 3; position <= 4; ++position) {
    auto *input = module.definition(instruction.value(position));
    auto *type = input ? module.definition(input->type) : nullptr;
    if (!input || input->op == Op::Undef ||
        !can_rewrite_result(module, input->result) || !type ||
        type->op != Op::TypeVector || type->count != 4 ||
        type->value(2) != output->value(2) || type->value(3) > 0xffffu)
      return false;
    total += type->value(3);
  }
  for (Word position = 5; position < instruction.count; ++position)
    if (instruction.value(position) >= total)
      return false;
  return true;
}

auto rewrite_extract(const Module &module, const Instruction &instruction)
    -> Option<InstructionData> {
  if (instruction.op != Op::CompositeExtract || instruction.count < 5)
    return None();
  auto *source = module.definition(instruction.value(3));
  if (!source || !can_rewrite_result(module, source->result))
    return None();
  auto indices = composite_indices(instruction, 4);
  auto type = composite_type(module, source->type, indices.as_slice());
  if (type.is_none() || *type != instruction.type)
    return None();
  if (source->op == Op::CompositeInsert && source->count >= 6) {
    auto inserted_indices = composite_indices(*source, 5);
    auto inserted_type =
        composite_type(module, source->type, inserted_indices.as_slice());
    auto *inserted = module.definition(source->value(3));
    auto *original = module.definition(source->value(4));
    if (inserted_type.is_none() || !inserted || !original ||
        inserted->op == Op::Undef || original->op == Op::Undef ||
        !can_rewrite_result(module, inserted->result) ||
        !can_rewrite_result(module, original->result) ||
        inserted->type != *inserted_type || original->type != source->type)
      return None();
    usize common{};
    while (common < indices.len() && common < inserted_indices.len() &&
           indices[common] == inserted_indices[common])
      ++common;
    if (common == indices.len())
      return None();
    auto input =
        common == inserted_indices.len() ? inserted->result : original->result;
    auto operands = words(instruction.type, instruction.result, input);
    for (usize index = common == inserted_indices.len() ? common : usize(0);
         index < indices.len(); ++index)
      operands.push(Word(indices[index]));
    return Some(InstructionData{Op::CompositeExtract, rstd::move(operands)});
  }
  if (instruction.count == 5 && checked_shuffle(module, *source)) {
    auto selector = source->value(instruction.value(4) + 5);
    auto *first = module.definition(source->value(3));
    auto width = vector_length(module, first->type);
    auto input = source->value(selector < width ? 3 : 4);
    if (selector >= width)
      selector -= width;
    return Some(InstructionData{
        Op::CompositeExtract,
        words(instruction.type, instruction.result, input, selector)});
  }
  return None();
}

auto rewrite_shuffle(const Module &module, const Instruction &instruction)
    -> Option<InstructionData> {
  if (!checked_shuffle(module, instruction))
    return None();
  auto *left = module.definition(instruction.value(3));
  auto left_width = vector_length(module, left->type);
  for (Word position = 3; position <= 4; ++position) {
    auto *feeder = module.definition(instruction.value(position));
    if (!feeder || !checked_shuffle(module, *feeder))
      continue;
    auto *feeder_left = module.definition(feeder->value(3));
    auto feeder_width = vector_length(module, feeder_left->type);
    Word selected = 0;
    bool compatible = true;
    Vec<Word> selectors;
    for (Word index = 5; index < instruction.count; ++index) {
      auto selector = instruction.value(index);
      if ((position == 3) == (selector < left_width)) {
        if (position == 4)
          selector -= left_width;
        selector = feeder->value(selector + 5);
        auto input = feeder->value(selector < feeder_width ? 3 : 4);
        if (selected && selected != input) {
          compatible = false;
          break;
        }
        selected = input;
        if (selector >= feeder_width)
          selector -= feeder_width;
        if (position == 4)
          selector += left_width;
      }
      selectors.push(Word(selector));
    }
    if (!compatible || !selected)
      continue;
    auto new_left = position == 3 ? selected : instruction.value(3);
    auto new_right = position == 4 ? selected : instruction.value(4);
    auto operands =
        words(instruction.type, instruction.result, new_left, new_right);
    auto new_width = vector_length(module, module.definition(new_left)->type);
    for (usize index{}; index < selectors.len(); ++index) {
      auto selector = selectors[index];
      if (position == 3 &&
          instruction.value(Word(index.to_primitive()) + 5) >= left_width)
        selector = selector - left_width + new_width;
      operands.push(Word(selector));
    }
    return Some(InstructionData{Op::VectorShuffle, rstd::move(operands)});
  }
  return None();
}

auto rewrite_composite(const Module &module, const Instruction &instruction)
    -> Option<InstructionData> {
  if (instruction.op == Op::VectorExtractDynamic && instruction.count == 5) {
    auto *source = module.definition(instruction.value(3));
    auto *type = source ? module.definition(source->type) : nullptr;
    auto index = integer_value(module, instruction.value(4));
    if (!source || source->op == Op::Undef ||
        !can_rewrite_result(module, source->result) || !type ||
        type->op != Op::TypeVector || type->count != 4 ||
        type->value(2) != instruction.type || index.is_none() ||
        index->shape.boolean || index->bits >= type->value(3))
      return None();
    return Some(InstructionData{Op::CompositeExtract,
                                words(instruction.type, instruction.result,
                                      source->result, Word(index->bits))});
  }
  auto extract = rewrite_extract(module, instruction);
  return extract.is_some() ? rstd::move(extract)
                           : rewrite_shuffle(module, instruction);
}
} // namespace spirvto
