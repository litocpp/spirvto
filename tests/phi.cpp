#include <rstd/test/gtest.hpp>
import rstd;
import spirvto;

using namespace rstd::prelude;
using namespace rstd::literals;
using namespace spirvto;
using namespace spirvto::spv;

struct PhiModule {
  Builder builder;
  Id type, entry, first, output, input, condition;

  PhiModule() {
    auto &b = builder;
    b.emit(Section::Capabilities, Op::Capability, Capability::Shader);
    b.emit(Section::MemoryModel, Op::MemoryModel, AddressingModel::Logical,
           MemoryModel::GLSL450);
    auto void_type = b.declare(Op::TypeVoid, {});
    auto function_type = b.declare(Op::TypeFunction, words(void_type));
    type = b.integer(32);
    auto pointer = b.pointer(type, StorageClass::Private);
    output = b.variable(pointer, StorageClass::Private);
    auto source = b.variable(pointer, StorageClass::Private);
    auto condition_source = b.variable(
        b.pointer(b.boolean(), StorageClass::Private), StorageClass::Private);
    entry = b.id();
    b.entry_point(ExecutionModel::GLCompute, entry, "main"_str);
    b.emit(Section::ExecutionModes, Op::ExecutionMode, entry,
           ExecutionMode::LocalSize, 1u, 1u, 1u);
    b.emit(Section::Functions, Op::Function, void_type, entry,
           FunctionControl::None, function_type);
    first = label();
    input = b.result(Section::Functions, Op::Load, type, source);
    condition =
        b.result(Section::Functions, Op::Load, b.boolean(), condition_source);
  }
  auto label() -> Id {
    auto id = builder.id();
    label(id);
    return id;
  }
  void label(Id id) { builder.emit(Section::Functions, Op::Label, id); }
  void branch(Id id) { builder.emit(Section::Functions, Op::Branch, id); }
  void store(Id id) { builder.emit(Section::Functions, Op::Store, output, id); }
  auto finish() -> Module {
    builder.emit(Section::Functions, Op::Return);
    builder.emit(Section::Functions, Op::FunctionEnd);
    return builder.finish_module().unwrap();
  }
};

static auto phi_loop(PhiModule &source, bool multiple, bool decorated,
                     bool identical) -> Id {
  auto &b = source.builder;
  auto header = b.id(), body = b.id(), continuation = b.id(), merge = b.id();
  auto phi = b.id();
  auto other = multiple ? b.constant(source.type, 9, 32)
                        : (identical ? source.input : phi);
  source.branch(header);
  source.label(header);
  b.emit(Section::Functions, Op::Phi, source.type, phi, source.input,
         source.first, other, continuation);
  b.string_instruction(Section::Debug, Op::Name, words(phi), "carry"_str);
  if (decorated)
    b.emit(Section::Annotations, Op::Decorate, phi,
           Decoration::RelaxedPrecision);
  b.emit(Section::Functions, Op::LoopMerge, merge, continuation,
         LoopControl::None);
  source.branch(body);
  source.label(body);
  source.store(phi);
  source.branch(continuation);
  source.label(continuation);
  b.emit(Section::Functions, Op::BranchConditional, source.condition, header,
         merge);
  source.label(merge);
  source.store(phi);
  return phi;
}

TEST(SpirvPhi, RemovesSelfAndIdenticalInputsAndTheirNames) {
  for (bool identical : array<bool, 2>{false, true}) {
    PhiModule source;
    auto phi = phi_loop(source, false, false, identical);
    auto module = source.finish();
    auto report = simplify_phis(module);
    ASSERT_TRUE(report.is_ok());
    EXPECT_EQ(report->simplified, 1u);
    EXPECT_EQ(module.definition(phi.value), nullptr);
    for (const auto &instruction : module.instructions())
      if (!instruction.erased) {
        EXPECT_NE(instruction.op, Op::Name);
        if (instruction.op == Op::Store)
          EXPECT_EQ(instruction.value(2), source.input.value);
      }
    auto encoded = module.encode_words();
    ASSERT_TRUE(Module::parse(encoded.as_slice()).is_ok());
    ASSERT_TRUE(simplify_phis(module).is_ok());
    EXPECT_EQ(module.encode_words(), encoded);
  }
}

TEST(SpirvPhi, RetainsMultipleValuesAndSemanticDecorations) {
  for (bool decorated : array<bool, 2>{false, true}) {
    PhiModule source;
    auto phi = phi_loop(source, !decorated, decorated, false);
    auto module = source.finish();
    auto before = module.encode_words();
    auto report = simplify_phis(module);
    ASSERT_TRUE(report.is_ok());
    EXPECT_EQ(report->simplified, 0u);
    EXPECT_NE(module.definition(phi.value), nullptr);
    EXPECT_EQ(module.encode_words(), before);
  }
}

TEST(SpirvPhi, RetainsUnreachableSelfAndMutualCycles) {
  PhiModule source;
  auto &b = source.builder;
  auto merge = b.id();
  source.branch(merge);
  auto unreachable = source.label();
  auto self = b.id(), left = b.id(), right = b.id();
  b.emit(Section::Functions, Op::Phi, source.type, self, self, unreachable);
  b.emit(Section::Functions, Op::Phi, source.type, left, right, unreachable);
  b.emit(Section::Functions, Op::Phi, source.type, right, left, unreachable);
  source.branch(unreachable);
  source.label(merge);
  auto module = source.finish();
  auto before = module.encode_words();
  auto report = simplify_phis(module);
  ASSERT_TRUE(report.is_ok());
  EXPECT_EQ(report->simplified, 0u);
  EXPECT_EQ(module.encode_words(), before);
}

TEST(SpirvPhi, CleanupConvergesWithoutCfgAndReportsItsBudget) {
  for (Word rounds : array<Word, 2>{1u, 8u}) {
    PhiModule source;
    auto &b = source.builder;
    auto one = b.constant(source.type, 1, 32);
    auto first =
        b.result(Section::Functions, Op::IAdd, source.type, source.input, one);
    source.store(first);
    auto phi = phi_loop(source, false, false, false);
    auto repeated =
        b.result(Section::Functions, Op::IAdd, source.type, phi, one);
    source.store(repeated);
    auto module = source.finish();
    OptimizationOptions options;
    options.control_flow = false;
    options.inline_functions = false;
    options.max_cleanup_rounds = rounds;
    auto report = optimize(module, options);
    ASSERT_TRUE(report.is_ok());
    EXPECT_EQ(report->phis_simplified, 1u);
    EXPECT_EQ(report->cross_block_commoned, 1u);
    EXPECT_EQ(report->cleanup_limit_reached, rounds == 1u);
    EXPECT_EQ(report->cleanup_rounds, rounds == 1u ? 1u : 2u);
    EXPECT_EQ(module.definition(repeated.value), nullptr);
    auto before = module.encode_words();
    auto second = optimize(module, options);
    ASSERT_TRUE(second.is_ok());
    EXPECT_EQ(second->phis_simplified, 0u);
    EXPECT_EQ(second->commoned, 0u);
    EXPECT_FALSE(second->cleanup_limit_reached);
    EXPECT_EQ(module.encode_words(), before);
  }
}
