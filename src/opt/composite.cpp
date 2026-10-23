module spirvto;
import :opt.support;
import :opt.semantics;
import :opt.composite;
import rstd;

using namespace rstd::prelude;
using spirvto::spv::Op;

namespace spirvto {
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
  if (!definition || module.has_annotations(value) ||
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
    if (replaceable(module, instruction, id))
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
    if (source && source->op == Op::CompositeInsert &&
        source->count == instruction.count + 1 &&
        !module.has_annotations(selected)) {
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
      if (!part || module.has_annotations(part->result) ||
          part->op != Op::CompositeExtract || part->count != 5 ||
          part->value(4) != index || (index && part->value(3) != composite))
        return None();
      composite = part->value(3);
    }
    return existing(composite);
  }
  return None();
}
} // namespace spirvto
