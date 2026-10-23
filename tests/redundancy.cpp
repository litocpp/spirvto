#include <rstd/test/gtest.hpp>
import rstd;
import spirvto;

using namespace rstd::prelude;
using namespace rstd::literals;
using namespace spirvto;
using namespace spirvto::spv;

struct RedundancyModule {
  Builder builder;
  Id void_type, signature, type, entry, block, value, one, condition, output;

  RedundancyModule() {
    builder.emit(Section::Capabilities, Op::Capability, Capability::Shader);
    builder.emit(Section::MemoryModel, Op::MemoryModel,
                 AddressingModel::Logical, MemoryModel::GLSL450);
    void_type = builder.declare(Op::TypeVoid, {});
    signature = builder.declare(Op::TypeFunction, words(void_type));
    type = builder.integer(32);
    one = builder.constant(type, 1, 32);
    const auto boolean = builder.boolean();
    output = builder.variable(builder.pointer(type, StorageClass::Private),
                              StorageClass::Private);
    const auto predicate = builder.variable(
        builder.pointer(boolean, StorageClass::Private), StorageClass::Private);
    entry = builder.id();
    builder.entry_point(ExecutionModel::GLCompute, entry, "main"_str);
    builder.emit(Section::ExecutionModes, Op::ExecutionMode, entry,
                 ExecutionMode::LocalSize, 1u, 1u, 1u);
    builder.emit(Section::Functions, Op::Function, void_type, entry,
                 FunctionControl::None, signature);
    block = builder.id();
    label(block);
    value = builder.result(Section::Functions, Op::Load, type, output);
    condition =
        builder.result(Section::Functions, Op::Load, boolean, predicate);
  }
  void label(Id id) { builder.emit(Section::Functions, Op::Label, id); }
  void branch(Id id) { builder.emit(Section::Functions, Op::Branch, id); }
  auto add() -> Id {
    return builder.result(Section::Functions, Op::IAdd, type, value, one);
  }
  void store(Id id) { builder.emit(Section::Functions, Op::Store, output, id); }
  void end() {
    builder.emit(Section::Functions, Op::Return);
    builder.emit(Section::Functions, Op::FunctionEnd);
  }
  auto finish() -> Module { return builder.finish_module().unwrap(); }
};

static auto redundancy_count(const Module &module, Op op) -> Word {
  Word result = 0;
  for (const auto &instruction : module.instructions())
    result += !instruction.erased && instruction.op == op;
  return result;
}

static void redundancy_roundtrip(const Module &module) {
  auto encoded = module.encode_words();
  auto parsed = Module::parse(encoded.as_slice());
  ASSERT_TRUE(parsed.is_ok());
  EXPECT_EQ(parsed->encode_words(), encoded);
  for (const auto &instruction : module.instructions())
    if (!instruction.erased)
      for (auto id : instruction.ids)
        EXPECT_NE(module.definition(id), nullptr);
}

TEST(SpirvDominance, TracksReachabilityOrderPhiEdgesAndRevision) {
  RedundancyModule source;
  auto &b = source.builder;
  const auto common = source.add();
  const auto later = source.add();
  const auto left = b.id(), right = b.id(), merge = b.id(), dead = b.id();
  b.emit(Section::Functions, Op::SelectionMerge, merge, SelectionControl::None);
  b.emit(Section::Functions, Op::BranchConditional, source.condition, left,
         right);
  source.label(left);
  const auto left_value = source.add();
  source.branch(merge);
  source.label(right);
  const auto right_value = source.add();
  source.branch(merge);
  source.label(merge);
  const auto phi = b.result(Section::Functions, Op::Phi, source.type,
                            left_value, left, right_value, right);
  source.store(phi);
  b.emit(Section::Functions, Op::Return);
  source.label(dead);
  b.emit(Section::Functions, Op::Unreachable);
  b.emit(Section::Functions, Op::FunctionEnd);
  auto module = source.finish();
  const auto dominance = Dominance::build(module).unwrap();
  const auto common_handle = module.definition_index(common.value).unwrap();
  const auto later_handle = module.definition_index(later.value).unwrap();
  const auto phi_handle = module.definition_index(phi.value).unwrap();
  EXPECT_TRUE(dominance.valid_for(module));
  EXPECT_TRUE(dominance.dominates(module, source.block.value, merge.value));
  EXPECT_FALSE(dominance.dominates(module, left.value, merge.value));
  EXPECT_FALSE(dominance.dominates(module, left.value, right.value));
  EXPECT_FALSE(dominance.reachable(dead.value));
  EXPECT_TRUE(dominance.available_at(module, common.value, later_handle));
  EXPECT_FALSE(dominance.available_at(module, later.value, common_handle));
  EXPECT_TRUE(dominance.available_at(module, common.value, phi_handle));
  EXPECT_FALSE(dominance.available_at(module, left_value.value, phi_handle));
  EXPECT_TRUE(dominance.available_for_use(module, left_value.value,
                                          Use{phi_handle, 3}));
  EXPECT_FALSE(dominance.available_for_use(module, left_value.value,
                                           Use{phi_handle, 5}));
  EXPECT_FALSE(dominance.available_for_use(module, left_value.value,
                                           Use{phi_handle, 4}));
  auto other = Module::parse(module.encode_words()).unwrap();
  EXPECT_FALSE(dominance.valid_for(other));
  auto edit = module.edit();
  ASSERT_TRUE(edit.replace(later_handle,
                           module.clone_instruction(later_handle).unwrap())
                  .is_ok());
  ASSERT_TRUE(edit.commit().is_ok());
  EXPECT_FALSE(dominance.valid_for(module));
  EXPECT_FALSE(dominance.dominates(module, source.block.value, merge.value));
  EXPECT_FALSE(dominance.available_at(module, common.value, later_handle));
}

TEST(SpirvRedundancy,
     ReusesDominatingValuesAndCanonicalizesPendingReplacements) {
  RedundancyModule source;
  auto &b = source.builder;
  const auto common = source.add();
  const auto product =
      b.result(Section::Functions, Op::IMul, source.type, common, common);
  const auto left = b.id(), right = b.id(), merge = b.id();
  b.emit(Section::Functions, Op::SelectionMerge, merge, SelectionControl::None);
  b.emit(Section::Functions, Op::BranchConditional, source.condition, left,
         right);
  source.label(left);
  const auto left_value = source.add();
  const auto left_product = b.result(Section::Functions, Op::IMul, source.type,
                                     left_value, left_value);
  source.store(left_product);
  source.branch(merge);
  source.label(right);
  const auto right_value = source.add();
  source.branch(merge);
  source.label(merge);
  const auto phi = b.result(Section::Functions, Op::Phi, source.type,
                            left_value, left, right_value, right);
  const auto join_value = source.add();
  source.store(phi);
  source.store(join_value);
  source.end();
  auto module = source.finish();
  const auto report = eliminate_redundancy(module).unwrap();
  EXPECT_EQ(report.commoned, 4u);
  EXPECT_EQ(report.cross_block_commoned, 4u);
  EXPECT_EQ(report.local_commoned, 0u);
  EXPECT_EQ(redundancy_count(module, Op::IAdd), 1u);
  EXPECT_EQ(redundancy_count(module, Op::IMul), 1u);
  EXPECT_EQ(redundancy_count(module, Op::BranchConditional), 1u);
  EXPECT_NE(module.definition(product.value), nullptr);
  const auto incoming =
      module.phi_incoming(module.definition_index(phi.value).unwrap()).unwrap();
  ASSERT_EQ(incoming.len(), usize(2));
  EXPECT_EQ(incoming[usize(0)].value, common.value);
  EXPECT_EQ(incoming[usize(1)].value, common.value);
  redundancy_roundtrip(module);
  const auto encoded = module.encode_words();
  EXPECT_EQ(eliminate_redundancy(module).unwrap().commoned, 0u);
  EXPECT_EQ(module.encode_words(), encoded);
}

TEST(SpirvRedundancy, DoesNotReuseSiblingOrPartiallyRedundantValues) {
  RedundancyModule source;
  auto &b = source.builder;
  const auto left = b.id(), right = b.id(), merge = b.id();
  b.emit(Section::Functions, Op::SelectionMerge, merge, SelectionControl::None);
  b.emit(Section::Functions, Op::BranchConditional, source.condition, left,
         right);
  source.label(left);
  const auto left_value = source.add();
  source.store(left_value);
  source.branch(merge);
  source.label(right);
  const auto right_value = source.add();
  source.store(right_value);
  source.branch(merge);
  source.label(merge);
  const auto join_value = source.add();
  source.store(join_value);
  source.end();
  auto module = source.finish();
  const auto encoded = module.encode_words();
  EXPECT_EQ(eliminate_redundancy(module).unwrap().commoned, 0u);
  EXPECT_EQ(redundancy_count(module, Op::IAdd), 3u);
  EXPECT_EQ(module.encode_words(), encoded);
}

TEST(SpirvRedundancy, PreservesLoopStructureAndBackedgeAvailability) {
  RedundancyModule source;
  auto &b = source.builder;
  const auto common = source.add();
  const auto header = b.id(), body = b.id(), continuation = b.id(),
             merge = b.id();
  const auto next = b.id();
  source.branch(header);
  source.label(header);
  const auto phi = b.result(Section::Functions, Op::Phi, source.type, common,
                            source.block, next, continuation);
  source.store(source.add());
  b.emit(Section::Functions, Op::LoopMerge, merge, continuation,
         LoopControl::None);
  b.emit(Section::Functions, Op::BranchConditional, source.condition, body,
         merge);
  source.label(body);
  source.store(source.add());
  source.branch(continuation);
  source.label(continuation);
  b.emit(Section::Functions, Op::IAdd, source.type, next, phi, source.one);
  source.store(source.add());
  source.branch(header);
  source.label(merge);
  source.store(source.add());
  source.end();
  auto module = source.finish();
  const auto dominance = Dominance::build(module).unwrap();
  const auto phi_handle = module.definition_index(phi.value).unwrap();
  EXPECT_FALSE(dominance.available_at(module, next.value, phi_handle));
  EXPECT_TRUE(
      dominance.available_for_use(module, next.value, Use{phi_handle, 5}));
  EXPECT_FALSE(
      dominance.available_for_use(module, next.value, Use{phi_handle, 3}));
  const auto report = eliminate_redundancy(module).unwrap();
  EXPECT_EQ(report.cross_block_commoned, 4u);
  EXPECT_EQ(redundancy_count(module, Op::IAdd), 2u);
  EXPECT_EQ(redundancy_count(module, Op::LoopMerge), 1u);
  EXPECT_EQ(redundancy_count(module, Op::Phi), 1u);
  const auto incoming =
      module.phi_incoming(module.definition_index(phi.value).unwrap()).unwrap();
  EXPECT_EQ(incoming[usize(1)].value, next.value);
  redundancy_roundtrip(module);
}

TEST(SpirvRedundancy, RequiresMatchingFloatMetadataAndOperandOrder) {
  RedundancyModule source;
  auto &b = source.builder;
  const auto fp = b.declare(Op::TypeFloat, words(32u));
  const auto output =
      b.variable(b.pointer(fp, StorageClass::Private), StorageClass::Private);
  const auto value = b.result(Section::Functions, Op::Load, fp, output);
  const auto one = b.constant(fp, 0x3f800000u, 32);
  const auto common = b.result(Section::Functions, Op::FAdd, fp, value, one);
  b.emit(Section::Annotations, Op::Decorate, common, Decoration::NoContraction);
  const auto child = b.id();
  source.branch(child);
  source.label(child);
  const auto duplicate = b.result(Section::Functions, Op::FAdd, fp, value, one);
  b.emit(Section::Annotations, Op::Decorate, duplicate,
         Decoration::NoContraction);
  b.string_instruction(Section::Debug, Op::Name, words(duplicate),
                       "duplicate"_str);
  const auto undecorated =
      b.result(Section::Functions, Op::FAdd, fp, value, one);
  const auto flipped = b.result(Section::Functions, Op::FAdd, fp, one, value);
  b.emit(Section::Annotations, Op::Decorate, flipped,
         Decoration::NoContraction);
  const auto load = b.result(Section::Functions, Op::Load, fp, output);
  b.emit(Section::Functions, Op::Store, output, duplicate);
  b.emit(Section::Functions, Op::Store, output, undecorated);
  b.emit(Section::Functions, Op::Store, output, flipped);
  b.emit(Section::Functions, Op::Store, output, load);
  source.end();
  auto module = source.finish();
  const auto report = eliminate_redundancy(module).unwrap();
  EXPECT_EQ(report.cross_block_commoned, 1u);
  EXPECT_EQ(redundancy_count(module, Op::FAdd), 3u);
  EXPECT_EQ(module.definition(duplicate.value), nullptr);
  EXPECT_NE(module.definition(undecorated.value), nullptr);
  EXPECT_NE(module.definition(flipped.value), nullptr);
  EXPECT_NE(module.definition(load.value), nullptr);
  EXPECT_EQ(module.result_metadata(common.value).decorations.len(), usize(1));
  redundancy_roundtrip(module);
}

TEST(SpirvRedundancy, IgnoresUnreachableBlocksAndOtherFunctions) {
  RedundancyModule source;
  auto &b = source.builder;
  const auto common = b.result(Section::Functions, Op::IAdd, source.type,
                               source.one, source.one);
  source.store(common);
  b.emit(Section::Functions, Op::Return);
  const auto dead = b.id();
  source.label(dead);
  const auto unreachable = b.result(Section::Functions, Op::IAdd, source.type,
                                    source.one, source.one);
  source.store(unreachable);
  b.emit(Section::Functions, Op::Unreachable);
  b.emit(Section::Functions, Op::FunctionEnd);
  const auto helper = b.id();
  b.emit(Section::Functions, Op::Function, source.void_type, helper,
         FunctionControl::None, source.signature);
  source.label(b.id());
  const auto separate = b.result(Section::Functions, Op::IAdd, source.type,
                                 source.one, source.one);
  source.store(separate);
  source.end();
  auto module = source.finish();
  const auto encoded = module.encode_words();
  EXPECT_EQ(eliminate_redundancy(module).unwrap().commoned, 0u);
  EXPECT_EQ(redundancy_count(module, Op::IAdd), 3u);
  EXPECT_EQ(module.encode_words(), encoded);
}
