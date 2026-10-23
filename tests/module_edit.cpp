#include <rstd/test/gtest.hpp>
import rstd;
import spirvto;

using namespace rstd::prelude;
using namespace spirvto;
using namespace spirvto::spv;

struct EditModule {
  Builder builder;
  Id void_type, function_type, entry, block;
  EditModule() {
    void_type = builder.declare(Op::TypeVoid, {});
    function_type = builder.declare(Op::TypeFunction, words(void_type));
    entry = builder.id();
    block = builder.id();
    builder.emit(Section::Functions, Op::Function, void_type, entry,
                 FunctionControl::None, function_type);
    builder.emit(Section::Functions, Op::Label, block);
  }
  auto finish() -> Module {
    builder.emit(Section::Functions, Op::Return);
    builder.emit(Section::Functions, Op::FunctionEnd);
    return builder.finish_module().unwrap();
  }
};

TEST(ModuleEdit, FailedCommitKeepsEncodingBoundAndHandles) {
  EditModule source;
  auto type = source.builder.integer(32);
  auto value = source.builder.constant(type, 3, 32);
  auto sum =
      source.builder.result(Section::Functions, Op::IAdd, type, value, value);
  auto module = source.finish();
  const auto handle = module.definition_index(sum.value).unwrap();
  const auto before = module.encode_words();
  const auto bound = module.bound();
  auto edit = module.edit();
  auto undefined = edit.next_id().unwrap();
  ASSERT_TRUE(
      edit.replace(handle, InstructionData{Op::IAdd,
                                           words(type, sum, value, undefined)})
          .is_ok());
  auto result = edit.commit();
  ASSERT_TRUE(result.is_err());
  EXPECT_EQ(result.unwrap_err().kind, ErrorKind::InvalidId);
  EXPECT_EQ(module.bound(), bound);
  EXPECT_EQ(module.encode_words(), before);
  EXPECT_EQ(module.definition_index(sum.value).unwrap(), handle);
  EXPECT_EQ(module.instruction(handle)->value(4), value.value);
  EXPECT_TRUE(edit.commit().is_err());
}

TEST(ModuleEdit, KeepsStableHandlesAndLogicalOrderWithAddedConstants) {
  EditModule source;
  auto type = source.builder.integer(32);
  auto value = source.builder.constant(type, 3, 32);
  auto first =
      source.builder.result(Section::Functions, Op::IAdd, type, value, value);
  auto second =
      source.builder.result(Section::Functions, Op::ISub, type, value, value);
  auto module = source.finish();
  const auto first_handle = module.definition_index(first.value).unwrap();
  const auto second_handle = module.definition_index(second.value).unwrap();
  const auto added = module.constant(type.value, 7, 32).unwrap();
  auto edit = module.edit();
  const auto a = edit.next_id().unwrap();
  const auto b = edit.next_id().unwrap();
  const auto a_handle =
      edit.insert_before(first_handle,
                         InstructionData{Op::CopyObject, words(type, a, added)})
          .unwrap();
  const auto b_handle =
      edit.insert_before(first_handle,
                         InstructionData{Op::CopyObject, words(type, b, added)})
          .unwrap();
  ASSERT_TRUE(edit.move_before(second_handle, first_handle).is_ok());
  ASSERT_TRUE(edit.erase(first_handle).is_ok());
  ASSERT_TRUE(edit.commit().is_ok());
  EXPECT_EQ(module.definition_index(second.value).unwrap(), second_handle);
  EXPECT_EQ(module.definition_index(a).unwrap(), a_handle);
  EXPECT_EQ(module.definition_index(b).unwrap(), b_handle);
  EXPECT_EQ(module.instruction(first_handle), nullptr);
  auto cfg = module.control_flow().unwrap();
  const auto *block = cfg.block(source.block.value);
  ASSERT_NE(block, nullptr);
  ASSERT_EQ(block->instructions.len(), usize(5));
  EXPECT_EQ(block->instructions[usize(1)], a_handle);
  EXPECT_EQ(block->instructions[usize(2)], b_handle);
  EXPECT_EQ(block->instructions[usize(3)], second_handle);
  EXPECT_EQ(module.constant(type.value, 7, 32).unwrap(), added);
  bool saw_added = false;
  for (const auto handle : module.ordered_instructions()) {
    const auto *i = module.instruction(handle);
    if (i->result == added)
      saw_added = true;
    if (i->op == Op::Function)
      EXPECT_TRUE(saw_added);
  }
  EXPECT_EQ(Module::parse(module.encode_words()).unwrap().encode_words(),
            module.encode_words());
}

TEST(ModuleEdit, RemapsSwitchIdsWithoutChangingLiteralWords) {
  EditModule source;
  auto type = source.builder.integer(64);
  auto selector = source.builder.constant(type, 0, 64);
  auto replacement_selector = source.builder.constant(type, 1, 64);
  auto fallback = source.builder.id();
  auto matched = source.builder.id();
  source.builder.emit(Section::Functions, Op::Switch, selector, fallback,
                      fallback.value, matched.value, matched);
  source.builder.emit(Section::Functions, Op::Label, fallback);
  source.builder.emit(Section::Functions, Op::Return);
  source.builder.emit(Section::Functions, Op::Label, matched);
  auto module = source.finish();
  auto cfg = module.control_flow().unwrap();
  auto handle = *cfg.block(source.block.value)->terminator;
  auto targets = module.switch_targets(handle).unwrap();
  ASSERT_EQ(targets.cases.len(), usize(1));
  EXPECT_EQ(targets.width, 64u);
  EXPECT_EQ(targets.cases[usize(0)].literal,
            uint64_t(fallback.value) | (uint64_t(matched.value) << 32));
  array<IdReplacement, 3> replacements{
      IdReplacement{selector.value, replacement_selector.value},
      IdReplacement{fallback.value, matched.value},
      IdReplacement{matched.value, fallback.value}};
  InstructionRemap remap(replacements.as_slice());
  auto cloned = module.clone_instruction(handle, remap).unwrap();
  EXPECT_EQ(cloned.operands, words(replacement_selector, matched,
                                   fallback.value, matched.value, fallback));
  auto edit = module.edit();
  ASSERT_TRUE(edit.replace(handle, rstd::move(cloned)).is_ok());
  ASSERT_TRUE(edit.commit().is_ok());
  EXPECT_EQ(module.switch_targets(handle).unwrap().cases[usize(0)].literal,
            targets.cases[usize(0)].literal);
}

TEST(ModuleEdit, RebuildsPhiParentsAndUniquePredecessors) {
  EditModule source;
  auto type = source.builder.integer(32);
  auto value = source.builder.constant(type, 3, 32);
  auto boolean = source.builder.declare(Op::TypeBool, {});
  auto condition = source.builder.constant(boolean, 1, 1);
  auto left = source.builder.id();
  auto merge = source.builder.id();
  source.builder.emit(Section::Functions, Op::BranchConditional, condition,
                      left, left);
  source.builder.emit(Section::Functions, Op::Label, left);
  source.builder.emit(Section::Functions, Op::Branch, merge);
  source.builder.emit(Section::Functions, Op::Label, merge);
  auto phi =
      source.builder.result(Section::Functions, Op::Phi, type, value, left);
  auto module = source.finish();
  const auto left_handle = module.definition_index(left.value).unwrap();
  const auto phi_handle = module.definition_index(phi.value).unwrap();
  auto before = module.control_flow().unwrap();
  EXPECT_EQ(before.block(left.value)->predecessors.len(), usize(1));
  auto edit = module.edit();
  const auto renamed = edit.next_id().unwrap();
  ASSERT_TRUE(
      edit.replace(left_handle, InstructionData{Op::Label, words(renamed)})
          .is_ok());
  ASSERT_TRUE(edit.replace_all_uses(left.value, renamed).is_ok());
  ASSERT_TRUE(edit.commit().is_ok());
  auto incoming = module.phi_incoming(phi_handle).unwrap();
  ASSERT_EQ(incoming.len(), usize(1));
  EXPECT_EQ(incoming[usize(0)].parent, renamed);
  EXPECT_EQ(incoming[usize(0)].value, value.value);
  auto after = module.control_flow().unwrap();
  EXPECT_EQ(after.block(renamed)->predecessors.len(), usize(1));
  EXPECT_EQ(after.block(source.block.value)->successors.len(), usize(1));
  EXPECT_EQ(after.block(renamed)->successors[usize(0)], merge.value);
  EXPECT_EQ(module.definition_index(renamed).unwrap(), left_handle);
}

TEST(ModuleEdit, RejectsEditsAfterOtherModuleMutations) {
  for (Word mutation = 0; mutation < 3; ++mutation) {
    EditModule source;
    auto type = source.builder.integer(32);
    auto first = source.builder.constant(type, 3, 32);
    auto second = source.builder.constant(type, 7, 32);
    source.builder.result(Section::Functions, Op::IAdd, type, first, first);
    auto module = source.finish();
    auto edit = module.edit();
    ASSERT_TRUE(edit.next_id().is_ok());
    if (mutation == 0)
      ASSERT_TRUE(module.constant(type.value, 11, 32).is_ok());
    else if (mutation == 1)
      ASSERT_TRUE(
          module.erase(module.definition_index(second.value).unwrap()).is_ok());
    else
      ASSERT_TRUE(module.replace_all_uses(first.value, second.value).is_ok());
    const auto before = module.encode_words();
    const auto bound = module.bound();
    auto result = edit.commit();
    ASSERT_TRUE(result.is_err());
    EXPECT_EQ(result.unwrap_err().kind, ErrorKind::InvalidRewrite);
    EXPECT_EQ(module.encode_words(), before);
    EXPECT_EQ(module.bound(), bound);
  }
}

TEST(ModuleEdit, LocalCommoningUsesLogicalInstructionOrder) {
  EditModule source;
  auto type = source.builder.integer(32);
  auto pointer = source.builder.pointer(type, StorageClass::Private);
  auto memory = source.builder.variable(pointer, StorageClass::Private);
  auto x = source.builder.result(Section::Functions, Op::Load, type, memory);
  auto y = source.builder.result(Section::Functions, Op::Load, type, memory);
  auto first = source.builder.result(Section::Functions, Op::IAdd, type, x, y);
  source.builder.emit(Section::Functions, Op::Store, memory, first);
  auto second = source.builder.result(Section::Functions, Op::IAdd, type, x, y);
  source.builder.emit(Section::Functions, Op::Store, memory, second);
  auto module = source.finish();
  const auto first_handle = module.definition_index(first.value).unwrap();
  const auto second_handle = module.definition_index(second.value).unwrap();
  usize store_handle{};
  for (const auto handle : module.ordered_instructions()) {
    const auto *i = module.instruction(handle);
    if (i->op == Op::Store && i->value(2) == second.value)
      store_handle = handle;
  }
  auto edit = module.edit();
  ASSERT_TRUE(edit.move_before(second_handle, first_handle).is_ok());
  ASSERT_TRUE(edit.move_before(store_handle, first_handle).is_ok());
  ASSERT_TRUE(edit.commit().is_ok());
  auto result = optimize_local(module);
  ASSERT_TRUE(result.is_ok());
  EXPECT_EQ(result->commoned, 1u);
  EXPECT_EQ(module.definition(first.value), nullptr);
  EXPECT_NE(module.definition(second.value), nullptr);
  EXPECT_EQ(module.instruction(store_handle)->value(2), second.value);
}
