#include <rstd/test/gtest.hpp>
import rstd;
import spirvto;

using namespace rstd::prelude;
using namespace rstd::literals;
using namespace spirvto;
using namespace spirvto::spv;

struct ControlFlowModule {
  Builder builder;
  Id void_type;
  Id function_type;
  Id entry;
  Id block;

  ControlFlowModule() {
    builder.emit(Section::Capabilities, Op::Capability, Capability::Shader);
    builder.emit(Section::MemoryModel, Op::MemoryModel,
                 AddressingModel::Logical, MemoryModel::GLSL450);
    void_type = builder.declare(Op::TypeVoid, {});
    function_type = builder.declare(Op::TypeFunction, words(void_type));
    entry = builder.id();
    builder.entry_point(ExecutionModel::GLCompute, entry, "main"_str);
    builder.emit(Section::ExecutionModes, Op::ExecutionMode, entry,
                 ExecutionMode::LocalSize, 1u, 1u, 1u);
    begin(entry);
    block = label();
  }
  void begin(Id id) {
    builder.emit(Section::Functions, Op::Function, void_type, id,
                 FunctionControl::None, function_type);
  }
  auto label() -> Id {
    auto result = builder.id();
    label(result);
    return result;
  }
  void label(Id id) { builder.emit(Section::Functions, Op::Label, id); }
  void branch(Id id) { builder.emit(Section::Functions, Op::Branch, id); }
  void end() {
    builder.emit(Section::Functions, Op::Return);
    builder.emit(Section::Functions, Op::FunctionEnd);
  }
  auto output(Id type) -> Id {
    return builder.variable(builder.pointer(type, StorageClass::Private),
                            StorageClass::Private);
  }
  void store(Id pointer, Id value) {
    builder.emit(Section::Functions, Op::Store, pointer, value);
  }
  auto finish() -> Module { return builder.finish_module().unwrap(); }
};

static auto count(const Module &module, Op op) -> Word {
  Word result = 0;
  for (const auto &instruction : module.instructions())
    result += !instruction.erased && instruction.op == op;
  return result;
}

static void check_roundtrip(const Module &module) {
  auto encoded = module.encode_words();
  auto parsed = Module::parse(encoded.as_slice());
  ASSERT_TRUE(parsed.is_ok());
  EXPECT_EQ(parsed->encode_words(), encoded);
  for (const auto &instruction : module.instructions())
    if (!instruction.erased)
      for (auto id : instruction.ids)
        EXPECT_NE(module.definition(id), nullptr);
}

TEST(SpirvControlFlow, ConstantSelectionRemovesDeadSideEffectsAndRepairsPhi) {
  ControlFlowModule source;
  auto &b = source.builder;
  auto type = b.integer(32);
  auto yes = b.constant(b.boolean(), 1, 1);
  auto first = b.constant(type, 11, 32);
  auto second = b.constant(type, 19, 32);
  auto output = source.output(type);
  auto left = b.id(), right = b.id(), merge = b.id();
  b.emit(Section::Functions, Op::SelectionMerge, merge, SelectionControl::None);
  b.emit(Section::Functions, Op::BranchConditional, yes, left, right);
  source.label(left);
  source.branch(merge);
  source.label(right);
  source.store(output, second);
  source.branch(merge);
  source.label(merge);
  auto phi =
      b.result(Section::Functions, Op::Phi, type, first, left, second, right);
  b.string_instruction(Section::Debug, Op::Name, words(phi), "selected"_str);
  source.store(output, phi);
  source.end();
  auto module = source.finish();
  ASSERT_TRUE(optimize_control_flow(module).is_ok());
  EXPECT_EQ(count(module, Op::BranchConditional), 0u);
  EXPECT_EQ(count(module, Op::SelectionMerge), 0u);
  EXPECT_EQ(count(module, Op::Phi), 0u);
  EXPECT_EQ(count(module, Op::Name), 0u);
  EXPECT_EQ(count(module, Op::Store), 1u);
  EXPECT_EQ(count(module, Op::Label), 1u);
  for (const auto &instruction : module.instructions())
    if (!instruction.erased && instruction.op == Op::Store)
      EXPECT_EQ(instruction.value(2), first.value);
  check_roundtrip(module);
  auto encoded = module.encode_words();
  ASSERT_TRUE(optimize_control_flow(module).is_ok());
  EXPECT_EQ(module.encode_words(), encoded);
}

TEST(SpirvControlFlow, ConstantSwitchUsesFullWidthLiteral) {
  for (bool match : array<bool, 2>{false, true}) {
    ControlFlowModule source;
    auto &b = source.builder;
    b.emit(Section::Capabilities, Op::Capability, Capability::Int64);
    auto type = b.integer(64);
    auto selector =
        b.constant(type, match ? 0x100000007ull : 0x200000007ull, 64);
    auto first = b.constant(type, 11, 64);
    auto second = b.constant(type, 19, 64);
    auto output = source.output(type);
    auto fallback = b.id(), chosen = b.id(), merge = b.id();
    b.emit(Section::Functions, Op::SelectionMerge, merge,
           SelectionControl::None);
    b.emit(Section::Functions, Op::Switch, selector, fallback, 7u, 1u, chosen);
    source.label(fallback);
    source.store(output, first);
    source.branch(merge);
    source.label(chosen);
    source.store(output, second);
    source.branch(merge);
    source.label(merge);
    source.end();
    auto module = source.finish();
    ASSERT_TRUE(optimize_control_flow(module).is_ok());
    EXPECT_EQ(count(module, Op::Switch), 0u);
    EXPECT_EQ(count(module, Op::Store), 1u);
    for (const auto &instruction : module.instructions())
      if (!instruction.erased && instruction.op == Op::Store)
        EXPECT_EQ(instruction.value(2), match ? second.value : first.value);
    check_roundtrip(module);
  }
}

TEST(SpirvControlFlow, UnreachableCycleAndPhiInputAreRemovedTogether) {
  ControlFlowModule source;
  auto &b = source.builder;
  auto type = b.integer(32);
  auto first = b.constant(type, 11, 32);
  auto second = b.constant(type, 19, 32);
  auto output = source.output(type);
  auto dead = b.id(), join = b.id();
  source.branch(join);
  source.label(dead);
  auto dependent = b.result(Section::Functions, Op::Phi, type, second, dead);
  source.store(output, dependent);
  auto condition = b.declare(Op::Undef, words(b.boolean()));
  b.emit(Section::Functions, Op::LoopMerge, join, dead, LoopControl::None);
  b.emit(Section::Functions, Op::BranchConditional, condition, dead, join);
  source.label(join);
  auto phi = b.result(Section::Functions, Op::Phi, type, first, source.block,
                      dependent, dead);
  source.store(output, phi);
  source.end();
  auto module = source.finish();
  ASSERT_TRUE(optimize_control_flow(module).is_ok());
  EXPECT_EQ(count(module, Op::Phi), 0u);
  EXPECT_EQ(count(module, Op::Store), 1u);
  EXPECT_EQ(module.definition(dead.value), nullptr);
  check_roundtrip(module);
}

TEST(SpirvControlFlow, LoopContinueBackedgeAndMergeRemain) {
  ControlFlowModule source;
  auto &b = source.builder;
  auto no = b.constant(b.boolean(), 0, 1);
  auto header = b.id(), continuation = b.id(), merge = b.id();
  source.branch(header);
  source.label(header);
  b.emit(Section::Functions, Op::LoopMerge, merge, continuation,
         LoopControl::None);
  source.branch(continuation);
  source.label(continuation);
  b.emit(Section::Functions, Op::BranchConditional, no, header, merge);
  source.label(merge);
  source.end();
  auto module = source.finish();
  auto encoded = module.encode_words();
  ASSERT_TRUE(optimize_control_flow(module).is_ok());
  EXPECT_EQ(module.encode_words(), encoded);
  check_roundtrip(module);
}

TEST(SpirvControlFlow, UnreachableContinueKeepsItsSuccessorsAndHeaderPhi) {
  ControlFlowModule source;
  auto &b = source.builder;
  auto type = b.integer(32);
  auto first = b.constant(type, 1, 32), second = b.constant(type, 2, 32);
  auto output = source.output(type);
  auto header = b.id(), body = b.id(), continuation = b.id();
  auto backedge = b.id(), merge = b.id();
  source.branch(header);
  source.label(header);
  auto phi = b.result(Section::Functions, Op::Phi, type, first, source.block,
                      second, backedge);
  source.store(output, phi);
  b.emit(Section::Functions, Op::LoopMerge, merge, continuation,
         LoopControl::None);
  source.branch(body);
  source.label(body);
  b.emit(Section::Functions, Op::Return);
  source.label(continuation);
  source.branch(backedge);
  source.label(backedge);
  source.branch(header);
  source.label(merge);
  source.end();
  auto module = source.finish();
  ASSERT_TRUE(optimize_control_flow(module).is_ok());
  EXPECT_NE(module.definition(continuation.value), nullptr);
  EXPECT_NE(module.definition(backedge.value), nullptr);
  EXPECT_NE(module.definition(merge.value), nullptr);
  EXPECT_EQ(count(module, Op::Phi), 1u);
  check_roundtrip(module);
}

TEST(SpirvControlFlow, MergingBlockUpdatesSuccessorPhiParent) {
  ControlFlowModule source;
  auto &b = source.builder;
  auto type = b.integer(32);
  auto condition = b.declare(Op::Undef, words(b.boolean()));
  auto first = b.constant(type, 3, 32), second = b.constant(type, 7, 32);
  auto output = source.output(type);
  auto left = b.id(), middle = b.id(), right = b.id(), join = b.id();
  b.emit(Section::Functions, Op::SelectionMerge, join, SelectionControl::None);
  b.emit(Section::Functions, Op::BranchConditional, condition, left, right);
  source.label(left);
  source.branch(middle);
  source.label(middle);
  source.store(output, first);
  source.branch(join);
  source.label(right);
  source.branch(join);
  source.label(join);
  auto phi =
      b.result(Section::Functions, Op::Phi, type, first, middle, second, right);
  source.store(output, phi);
  source.end();
  auto module = source.finish();
  ASSERT_TRUE(optimize_control_flow(module).is_ok());
  EXPECT_EQ(module.definition(middle.value), nullptr);
  auto definition = module.definition(phi.value);
  ASSERT_NE(definition, nullptr);
  EXPECT_EQ(definition->value(4), left.value);
  EXPECT_EQ(definition->value(6), right.value);
  check_roundtrip(module);
}

TEST(SpirvControlFlow, RemovesUncalledFunctionsButKeepsTransitiveCalls) {
  ControlFlowModule source;
  auto &b = source.builder;
  auto called = b.id(), transitive = b.id(), unused = b.id();
  b.result(Section::Functions, Op::FunctionCall, source.void_type, called);
  source.end();
  source.begin(called);
  source.label();
  b.result(Section::Functions, Op::FunctionCall, source.void_type, transitive);
  source.end();
  source.begin(transitive);
  source.label();
  source.end();
  b.string_instruction(Section::Debug, Op::Name, words(unused), "unused"_str);
  source.begin(unused);
  source.label();
  source.end();
  auto module = source.finish();
  ASSERT_TRUE(optimize_control_flow(module).is_ok());
  EXPECT_EQ(count(module, Op::Function), 3u);
  EXPECT_NE(module.definition(called.value), nullptr);
  EXPECT_NE(module.definition(transitive.value), nullptr);
  EXPECT_EQ(module.definition(unused.value), nullptr);
  check_roundtrip(module);
}

TEST(SpirvControlFlow, KeepsDeadResultReferencedByLiveMetadata) {
  ControlFlowModule source;
  auto &b = source.builder;
  b.string_instruction(Section::Extensions, Op::Extension, {},
                       "SPV_KHR_non_semantic_info"_str);
  auto imported = b.id();
  b.string_instruction(Section::Imports, Op::ExtInstImport, words(imported),
                       "NonSemantic.AuxData"_str);
  auto type = b.integer(32);
  auto value = b.constant(type, 5, 32);
  auto dead = b.id(), live = b.id();
  source.branch(live);
  source.label(dead);
  auto referenced = b.result(Section::Functions, Op::IAdd, type, value, value);
  source.branch(live);
  source.label(live);
  b.result(Section::Functions, Op::ExtInst, source.void_type, imported, 1u,
           referenced);
  source.end();
  auto module = source.finish();
  ASSERT_TRUE(optimize_control_flow(module).is_ok());
  EXPECT_NE(module.definition(referenced.value), nullptr);
  EXPECT_NE(module.definition(dead.value), nullptr);
  EXPECT_EQ(count(module, Op::ExtInstImport), 1u);
  EXPECT_EQ(count(module, Op::ExtInst), 1u);
  check_roundtrip(module);
}

TEST(SpirvControlFlow, PreservesComplexSelectionAndReconvergenceExtension) {
  for (bool reconvergence : array<bool, 2>{false, true}) {
    ControlFlowModule source;
    auto &b = source.builder;
    if (reconvergence)
      b.string_instruction(Section::Extensions, Op::Extension, {},
                           "SPV_KHR_maximal_reconvergence"_str);
    auto yes = b.constant(b.boolean(), 1, 1);
    auto left = b.id(), right = b.id(), merge = b.id();
    b.emit(Section::Functions, Op::SelectionMerge, merge,
           SelectionControl::None);
    b.emit(Section::Functions, Op::BranchConditional, yes, left, right);
    source.label(left);
    if (reconvergence)
      source.branch(merge);
    else
      b.emit(Section::Functions, Op::Return);
    source.label(right);
    source.branch(merge);
    source.label(merge);
    source.end();
    auto module = source.finish();
    ASSERT_TRUE(optimize_control_flow(module).is_ok());
    EXPECT_EQ(count(module, Op::BranchConditional), 1u);
    EXPECT_EQ(count(module, Op::SelectionMerge), 1u);
    check_roundtrip(module);
  }
}

TEST(SpirvControlFlow, CollapsesLongStraightChainInOneRun) {
  ControlFlowModule source;
  auto &b = source.builder;
  auto type = b.integer(32);
  auto output = source.output(type);
  auto value = b.constant(type, 23, 32);
  for (Word index = 0; index < 24; ++index) {
    auto next = b.id();
    source.branch(next);
    source.label(next);
    source.store(output, value);
  }
  source.end();
  auto module = source.finish();
  auto report = optimize_control_flow(module);
  ASSERT_TRUE(report.is_ok());
  EXPECT_EQ(report->merged, 24u);
  EXPECT_EQ(count(module, Op::Label), 1u);
  EXPECT_EQ(count(module, Op::Store), 24u);
  check_roundtrip(module);
}

TEST(SpirvControlFlow, RepairsDecoratedPhiWithoutTransferringDecoration) {
  ControlFlowModule source;
  auto &b = source.builder;
  auto type = b.integer(32);
  auto yes = b.constant(b.boolean(), 1, 1);
  auto first = b.constant(type, 11, 32), second = b.constant(type, 19, 32);
  auto output = source.output(type);
  auto left = b.id(), right = b.id(), merge = b.id();
  b.emit(Section::Functions, Op::SelectionMerge, merge, SelectionControl::None);
  b.emit(Section::Functions, Op::BranchConditional, yes, left, right);
  source.label(left);
  source.branch(merge);
  source.label(right);
  source.branch(merge);
  source.label(merge);
  auto phi =
      b.result(Section::Functions, Op::Phi, type, first, left, second, right);
  b.emit(Section::Annotations, Op::Decorate, phi, Decoration::RelaxedPrecision);
  source.store(output, phi);
  source.end();
  auto module = source.finish();
  ASSERT_TRUE(optimize_control_flow(module).is_ok());
  auto definition = module.definition(phi.value);
  ASSERT_NE(definition, nullptr);
  EXPECT_EQ(definition->op, Op::Phi);
  EXPECT_EQ(definition->count, 5u);
  EXPECT_TRUE(module.has_annotations(phi.value));
  EXPECT_FALSE(module.has_annotations(first.value));
  check_roundtrip(module);
}
