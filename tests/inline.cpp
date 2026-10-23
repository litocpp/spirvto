#include <rstd/test/gtest.hpp>
import rstd;
import spirvto;

using namespace rstd::prelude;
using namespace rstd::literals;
using spirvto::Builder;
using spirvto::Id;
using spirvto::Module;
using spirvto::Section;
using spirvto::Word;
using spirvto::words;
using namespace spirvto::spv;

struct InlineModule {
  Builder builder;
  Id void_type, type, signature, entry, entry_block, helper, argument;

  explicit InlineModule(Word width = 32) {
    builder.emit(Section::Capabilities, Op::Capability, Capability::Shader);
    if (width == 16)
      builder.emit(Section::Capabilities, Op::Capability, Capability::Float16);
    if (width == 64) {
      builder.emit(Section::Capabilities, Op::Capability, Capability::Float64);
      builder.emit(Section::Capabilities, Op::Capability, Capability::Int64);
    }
    builder.emit(Section::MemoryModel, Op::MemoryModel,
                 AddressingModel::Logical, MemoryModel::GLSL450);
    void_type = builder.declare(Op::TypeVoid, {});
    type = builder.declare(Op::TypeFloat, words(width));
    signature = builder.declare(Op::TypeFunction, words(type, type));
    auto entry_signature = builder.declare(Op::TypeFunction, words(void_type));
    entry = builder.id();
    helper = builder.id();
    entry_block = builder.id();
    builder.entry_point(ExecutionModel::GLCompute, entry, "main"_str);
    builder.emit(Section::ExecutionModes, Op::ExecutionMode, entry,
                 ExecutionMode::LocalSize, 1u, 1u, 1u);
    argument = builder.constant(type,
                                width == 16   ? uint64_t(0x3c00)
                                : width == 32 ? uint64_t(0x3f800000)
                                              : 0x3ff0000000000000ull,
                                width);
    builder.emit(Section::Functions, Op::Function, void_type, entry,
                 FunctionControl::None, entry_signature);
    builder.emit(Section::Functions, Op::Label, entry_block);
  }
  auto call() -> Id {
    return builder.result(Section::Functions, Op::FunctionCall, type, helper,
                          argument);
  }
  void end() {
    builder.emit(Section::Functions, Op::Return);
    builder.emit(Section::Functions, Op::FunctionEnd);
  }
  auto begin_helper(FunctionControl control = FunctionControl::None) -> Id {
    builder.emit(Section::Functions, Op::Function, type, helper, control,
                 signature);
    auto parameter =
        builder.result(Section::Functions, Op::FunctionParameter, type);
    builder.emit(Section::Functions, Op::Label, builder.id());
    return parameter;
  }
  void return_value(Id result) {
    builder.emit(Section::Functions, Op::ReturnValue, result);
    builder.emit(Section::Functions, Op::FunctionEnd);
  }
  void simple_helper(FunctionControl control = FunctionControl::None) {
    auto parameter = begin_helper(control);
    return_value(builder.result(Section::Functions, Op::FAdd, type, parameter,
                                parameter));
  }
  auto finish() -> Module { return builder.finish_module().unwrap(); }
};

static auto inline_count(const Module &module, Op op, Word function = 0)
    -> Word {
  Word count = 0;
  for (const auto &instruction : module.instructions())
    count += !instruction.erased && instruction.op == op &&
             (!function || instruction.function == function);
  return count;
}

TEST(SpirvInline, ClonesFloatHelpersAndPreservesNamesAndDecorations) {
  for (auto width : array<Word, 2>{16u, 32u}) {
    InlineModule source(width);
    auto &builder = source.builder;
    auto call = source.call();
    builder.string_instruction(Section::Debug, Op::Name, words(call),
                               "answer"_str);
    builder.emit(Section::Annotations, Op::Decorate, call,
                 Decoration::RelaxedPrecision);
    source.end();
    auto parameter = source.begin_helper();
    auto sum = builder.result(Section::Functions, Op::FAdd, source.type,
                              parameter, parameter);
    builder.string_instruction(Section::Debug, Op::Name, words(sum), "sum"_str);
    builder.emit(Section::Annotations, Op::Decorate, sum,
                 Decoration::NoContraction);
    source.return_value(sum);
    auto module = source.finish();
    auto before = module.instructions().len();
    auto report = spirvto::inline_functions(module).unwrap();
    EXPECT_EQ(report.calls_inlined, 1u);
    EXPECT_EQ(module.instructions().len() - before,
              usize(report.instructions_added));
    EXPECT_EQ(inline_count(module, Op::FunctionCall), 0u);
    EXPECT_EQ(inline_count(module, Op::FAdd), 2u);
    EXPECT_EQ(inline_count(module, Op::Name), 3u);
    EXPECT_EQ(inline_count(module, Op::Decorate), 3u);
    const auto *result = module.definition(call.value);
    ASSERT_NE(result, nullptr);
    EXPECT_EQ(result->op, Op::CopyObject);
    EXPECT_TRUE(module.has_annotations(result->result));
    const auto *cloned_sum = module.definition(result->value(3));
    ASSERT_NE(cloned_sum, nullptr);
    EXPECT_EQ(cloned_sum->op, Op::FAdd);
    EXPECT_EQ(cloned_sum->function, source.entry.value);
    EXPECT_EQ(cloned_sum->value(3), source.argument.value);
    EXPECT_EQ(cloned_sum->value(4), source.argument.value);
    EXPECT_TRUE(module.has_annotations(cloned_sum->result));
    EXPECT_NE(cloned_sum->result, sum.value);
    EXPECT_TRUE(Module::parse(module.encode_words()).is_ok());
  }
}

TEST(SpirvInline, RemapsLoopPhiForwardReferencesAndSuccessorParents) {
  InlineModule source(64);
  auto &builder = source.builder;
  auto call = source.call();
  auto successor = builder.id();
  builder.emit(Section::Functions, Op::Branch, successor);
  builder.emit(Section::Functions, Op::Label, successor);
  auto answer = builder.result(Section::Functions, Op::Phi, source.type, call,
                               source.entry_block);
  source.end();
  auto integer = builder.integer(64);
  auto zero = builder.constant(integer, 0, 64);
  auto one = builder.constant(integer, 1, 64);
  auto limit = builder.constant(integer, 4, 64);
  auto parameter = source.begin_helper();
  auto first =
      builder.result(Section::Functions, Op::Bitcast, integer, parameter);
  auto initial_block = builder.id();
  builder.emit(Section::Functions, Op::Branch, initial_block);
  builder.emit(Section::Functions, Op::Label, initial_block);
  auto header = builder.id(), body = builder.id(), next = builder.id(),
       exit = builder.id();
  auto forward = builder.id();
  builder.emit(Section::Functions, Op::Branch, header);
  builder.emit(Section::Functions, Op::Label, header);
  auto phi = builder.result(Section::Functions, Op::Phi, integer, zero,
                            initial_block, forward, next);
  auto more = builder.result(Section::Functions, Op::ULessThan,
                             builder.boolean(), phi, limit);
  builder.emit(Section::Functions, Op::LoopMerge, exit, next,
               LoopControl::DontUnroll);
  builder.emit(Section::Functions, Op::BranchConditional, more, body, exit);
  builder.emit(Section::Functions, Op::Label, body);
  auto increment =
      builder.result(Section::Functions, Op::IAdd, integer, phi, one);
  builder.emit(Section::Functions, Op::Branch, next);
  builder.emit(Section::Functions, Op::Label, next);
  builder.emit(Section::Functions, Op::CopyObject, integer, forward, increment);
  builder.emit(Section::Functions, Op::Branch, header);
  builder.emit(Section::Functions, Op::Label, exit);
  auto bits = builder.result(Section::Functions, Op::IAdd, integer, first, phi);
  source.return_value(
      builder.result(Section::Functions, Op::Bitcast, source.type, bits));
  auto module = source.finish();
  auto report = spirvto::inline_functions(module).unwrap();
  EXPECT_EQ(report.calls_inlined, 1u);
  EXPECT_EQ(inline_count(module, Op::FunctionCall), 0u);
  EXPECT_EQ(inline_count(module, Op::LoopMerge, source.entry.value), 1u);
  const auto *result = module.definition(call.value);
  ASSERT_NE(result, nullptr);
  EXPECT_NE(result->block, source.entry_block.value);
  auto answer_handle = module.definition_index(answer.value).unwrap();
  auto incoming = module.phi_incoming(answer_handle).unwrap();
  ASSERT_EQ(incoming.len(), usize(1));
  EXPECT_EQ(incoming[usize(0)].value, call.value);
  EXPECT_EQ(incoming[usize(0)].parent, result->block);
  for (usize handle{}; handle < module.instructions().len(); ++handle) {
    const auto &instruction = module.instructions()[handle];
    if (instruction.erased || instruction.function != source.entry.value ||
        instruction.op != Op::Phi || instruction.result == answer.value)
      continue;
    auto edges = module.phi_incoming(handle).unwrap();
    ASSERT_EQ(edges.len(), usize(2));
    EXPECT_NE(edges[usize(1)].value, forward.value);
    EXPECT_NE(edges[usize(1)].parent, next.value);
    EXPECT_EQ(module.definition(edges[usize(1)].value)->function,
              source.entry.value);
    EXPECT_EQ(module.definition(edges[usize(1)].parent)->function,
              source.entry.value);
  }
  EXPECT_TRUE(Module::parse(module.encode_words()).is_ok());
  EXPECT_TRUE(module.control_flow().is_ok());
}

TEST(SpirvInline, BudgetsLeaveRejectedCallsUnchanged) {
  for (auto budget :
       array<spirvto::InlineOptions, 3>{spirvto::InlineOptions{0, 4096, 32},
                                        spirvto::InlineOptions{256, 0, 32},
                                        spirvto::InlineOptions{256, 4096, 0}}) {
    InlineModule source;
    source.call();
    source.end();
    source.simple_helper();
    auto module = source.finish();
    auto original = module.encode_words();
    auto report = spirvto::inline_functions(module, budget).unwrap();
    EXPECT_EQ(report.calls_inlined, 0u);
    EXPECT_EQ(report.skipped_budget, 1u);
    EXPECT_EQ(module.encode_words(), original);
  }
  InlineModule source;
  source.call();
  source.call();
  source.end();
  source.simple_helper();
  auto module = source.finish();
  auto report = spirvto::inline_functions(module, {.max_calls = 1}).unwrap();
  EXPECT_EQ(report.calls_inlined, 1u);
  EXPECT_EQ(report.skipped_budget, 1u);
  EXPECT_EQ(inline_count(module, Op::FunctionCall), 1u);
}

TEST(SpirvInline, KeepsImportedAndDontInlineFunctions) {
  {
    InlineModule source;
    source.call();
    source.end();
    auto &builder = source.builder;
    builder.emit(Section::Capabilities, Op::Capability, Capability::Linkage);
    auto linkage = array<Id, 1>{Id{Word(LinkageType::Import)}};
    builder.string_instruction(
        Section::Annotations, Op::Decorate,
        words(source.helper, Decoration::LinkageAttributes),
        "external_numeric"_str, linkage.as_slice());
    builder.emit(Section::Functions, Op::Function, source.type, source.helper,
                 FunctionControl::None, source.signature);
    builder.result(Section::Functions, Op::FunctionParameter, source.type);
    builder.emit(Section::Functions, Op::FunctionEnd);
    auto module = source.finish();
    auto original = module.encode_words();
    auto report = spirvto::inline_functions(module).unwrap();
    EXPECT_EQ(report.skipped_external, 1u);
    EXPECT_EQ(module.encode_words(), original);
  }
  {
    InlineModule source;
    source.call();
    source.end();
    source.simple_helper(FunctionControl::DontInline);
    auto module = source.finish();
    auto original = module.encode_words();
    auto report = spirvto::inline_functions(module).unwrap();
    EXPECT_EQ(report.skipped_dont_inline, 1u);
    EXPECT_EQ(module.encode_words(), original);
  }
}

TEST(SpirvInline, RejectsDirectAndMutualRecursion) {
  for (auto mutual : array<bool, 2>{false, true}) {
    InlineModule source;
    source.call();
    source.end();
    auto &builder = source.builder;
    auto second = mutual ? builder.id() : source.helper;
    auto parameter = source.begin_helper();
    source.return_value(builder.result(Section::Functions, Op::FunctionCall,
                                       source.type, second, parameter));
    if (mutual) {
      builder.emit(Section::Functions, Op::Function, source.type, second,
                   FunctionControl::None, source.signature);
      auto argument = builder.result(Section::Functions, Op::FunctionParameter,
                                     source.type);
      builder.emit(Section::Functions, Op::Label, builder.id());
      source.return_value(builder.result(Section::Functions, Op::FunctionCall,
                                         source.type, source.helper, argument));
    }
    auto module = source.finish();
    auto original = module.encode_words();
    auto report = spirvto::inline_functions(module).unwrap();
    EXPECT_EQ(report.calls_inlined, 0u);
    EXPECT_EQ(report.skipped_recursive, mutual ? 3u : 2u);
    EXPECT_EQ(module.encode_words(), original);
  }
}

TEST(SpirvInline, PreservesMergeHeadersAndRejectsMultipleReturns) {
  {
    InlineModule source;
    source.call();
    auto &builder = source.builder;
    auto merge = builder.id();
    auto condition =
        builder.declare(Op::ConstantTrue, words(builder.boolean()));
    builder.emit(Section::Functions, Op::SelectionMerge, merge,
                 SelectionControl::None);
    builder.emit(Section::Functions, Op::BranchConditional, condition, merge,
                 merge);
    builder.emit(Section::Functions, Op::Label, merge);
    source.end();
    source.simple_helper();
    auto module = source.finish();
    auto report = spirvto::inline_functions(module).unwrap();
    EXPECT_EQ(report.calls_inlined, 1u);
    EXPECT_EQ(report.direct_calls, 1u);
    EXPECT_EQ(inline_count(module, Op::Label, source.entry.value), 2u);
    EXPECT_EQ(inline_count(module, Op::SelectionMerge), 1u);
    EXPECT_TRUE(Module::parse(module.encode_words()).is_ok());
  }
  {
    InlineModule source;
    source.call();
    source.end();
    auto parameter = source.begin_helper();
    auto &builder = source.builder;
    auto left = builder.id(), right = builder.id();
    auto condition =
        builder.declare(Op::ConstantTrue, words(builder.boolean()));
    builder.emit(Section::Functions, Op::SelectionMerge, right,
                 SelectionControl::None);
    builder.emit(Section::Functions, Op::BranchConditional, condition, left,
                 right);
    builder.emit(Section::Functions, Op::Label, left);
    builder.emit(Section::Functions, Op::ReturnValue, parameter);
    builder.emit(Section::Functions, Op::Label, right);
    source.return_value(parameter);
    auto module = source.finish();
    auto original = module.encode_words();
    auto report = spirvto::inline_functions(module).unwrap();
    EXPECT_EQ(report.skipped_control_flow, 1u);
    EXPECT_EQ(module.encode_words(), original);
  }
}

TEST(SpirvInline, KeepsUnsupportedMetadataAndFunctionVariables) {
  {
    InlineModule source;
    source.call();
    source.end();
    auto parameter = source.begin_helper();
    source.builder.string_instruction(Section::Debug, Op::Name,
                                      words(parameter), "parameter"_str);
    source.return_value(parameter);
    auto module = source.finish();
    auto original = module.encode_words();
    auto report = spirvto::inline_functions(module).unwrap();
    EXPECT_EQ(report.skipped_metadata, 1u);
    EXPECT_EQ(module.encode_words(), original);
  }
  for (auto untyped : array<bool, 2>{false, true}) {
    InlineModule source;
    source.call();
    source.end();
    auto parameter = source.begin_helper();
    auto &builder = source.builder;
    if (untyped) {
      builder.emit(Section::Capabilities, Op::Capability,
                   Capability::UntypedPointersKHR);
      builder.string_instruction(Section::Extensions, Op::Extension, {},
                                 "SPV_KHR_untyped_pointers"_str);
      auto pointer = builder.declare(Op::TypeUntypedPointerKHR,
                                     words(StorageClass::Function));
      builder.result(Section::Functions, Op::UntypedVariableKHR, pointer,
                     StorageClass::Function, source.type);
    } else {
      auto pointer = builder.pointer(source.type, StorageClass::Function);
      builder.result(Section::Functions, Op::Variable, pointer,
                     StorageClass::Function);
    }
    source.return_value(parameter);
    auto module = source.finish();
    auto original = module.encode_words();
    auto report = spirvto::inline_functions(module).unwrap();
    EXPECT_EQ(report.skipped_unsupported, 1u);
    EXPECT_EQ(module.encode_words(), original);
  }
}

TEST(SpirvInline, KeepsMaximalReconvergence) {
  InlineModule source;
  source.builder.string_instruction(Section::Extensions, Op::Extension, {},
                                    "SPV_KHR_maximal_reconvergence"_str);
  source.call();
  source.end();
  source.simple_helper();
  auto module = source.finish();
  auto original = module.encode_words();
  auto report = spirvto::inline_functions(module).unwrap();
  EXPECT_EQ(report.calls_inlined, 0u);
  EXPECT_EQ(report.skipped_control_flow, 1u);
  EXPECT_EQ(module.encode_words(), original);
}

TEST(SpirvInline, DoesNotRemapLiteralOperands) {
  InlineModule source;
  auto call = source.call();
  source.end();
  auto parameter = source.begin_helper();
  auto &builder = source.builder;
  auto length = builder.constant(builder.integer(32), 16, 32);
  auto aggregate = builder.declare(Op::TypeArray, words(source.type, length));
  ASSERT_LT(parameter.value, 16u);
  auto composite = builder.result(
      Section::Functions, Op::CompositeConstruct, aggregate, parameter,
      parameter, parameter, parameter, parameter, parameter, parameter,
      parameter, parameter, parameter, parameter, parameter, parameter,
      parameter, parameter, parameter);
  auto extract = builder.result(Section::Functions, Op::CompositeExtract,
                                source.type, composite, parameter.value);
  source.return_value(extract);
  auto module = source.finish();
  auto report = spirvto::inline_functions(module).unwrap();
  EXPECT_EQ(report.calls_inlined, 1u);
  auto *result = module.definition(call.value);
  ASSERT_NE(result, nullptr);
  auto *cloned = module.definition(result->value(3));
  ASSERT_NE(cloned, nullptr);
  EXPECT_EQ(cloned->op, Op::CompositeExtract);
  EXPECT_EQ(cloned->value(4), parameter.value);
  EXPECT_NE(cloned->value(3), composite.value);
  EXPECT_TRUE(Module::parse(module.encode_words()).is_ok());
}

TEST(SpirvInline, InlinesUnreferencedVoidCalls) {
  InlineModule source;
  auto &builder = source.builder;
  auto signature = builder.declare(Op::TypeFunction, words(source.void_type));
  auto call = builder.result(Section::Functions, Op::FunctionCall,
                             source.void_type, source.helper);
  source.end();
  builder.emit(Section::Functions, Op::Function, source.void_type,
               source.helper, FunctionControl::None, signature);
  builder.emit(Section::Functions, Op::Label, builder.id());
  source.end();
  auto module = source.finish();
  auto report = spirvto::inline_functions(module).unwrap();
  EXPECT_EQ(report.calls_inlined, 1u);
  EXPECT_EQ(inline_count(module, Op::FunctionCall), 0u);
  EXPECT_EQ(module.definition(call.value), nullptr);
  EXPECT_TRUE(Module::parse(module.encode_words()).is_ok());
  EXPECT_TRUE(module.control_flow().is_ok());
}

TEST(SpirvInline, KeepsGroupDecoratedBodies) {
  InlineModule source;
  source.call();
  source.end();
  auto parameter = source.begin_helper();
  auto &builder = source.builder;
  auto sum = builder.result(Section::Functions, Op::FAdd, source.type,
                            parameter, parameter);
  auto group = builder.id();
  builder.emit(Section::Annotations, Op::DecorationGroup, group);
  builder.emit(Section::Annotations, Op::Decorate, group,
               Decoration::NoContraction);
  builder.emit(Section::Annotations, Op::GroupDecorate, group, sum);
  source.return_value(sum);
  auto module = source.finish();
  auto original = module.encode_words();
  auto report = spirvto::inline_functions(module).unwrap();
  EXPECT_EQ(report.skipped_metadata, 1u);
  EXPECT_EQ(module.encode_words(), original);
}

TEST(SpirvInline, PreservesContinueConstructsForLeafCalls) {
  InlineModule source;
  auto &builder = source.builder;
  auto header = builder.id(), body = builder.id(), next = builder.id(),
       exit = builder.id();
  auto condition = builder.declare(Op::ConstantTrue, words(builder.boolean()));
  builder.emit(Section::Functions, Op::Branch, header);
  builder.emit(Section::Functions, Op::Label, header);
  builder.emit(Section::Functions, Op::LoopMerge, exit, next,
               LoopControl::None);
  builder.emit(Section::Functions, Op::BranchConditional, condition, body,
               exit);
  builder.emit(Section::Functions, Op::Label, body);
  builder.emit(Section::Functions, Op::Branch, next);
  builder.emit(Section::Functions, Op::Label, next);
  source.call();
  builder.emit(Section::Functions, Op::Branch, header);
  builder.emit(Section::Functions, Op::Label, exit);
  source.end();
  source.simple_helper();
  auto module = source.finish();
  auto report = spirvto::inline_functions(module).unwrap();
  EXPECT_EQ(report.direct_calls, 1u);
  EXPECT_EQ(inline_count(module, Op::FunctionCall), 0u);
  auto flow = module.control_flow().unwrap();
  EXPECT_EQ(flow.block(header.value)->continue_target, next.value);
  EXPECT_EQ(flow.block(next.value)->successors[usize(0)], header.value);
  EXPECT_TRUE(Module::parse(module.encode_words()).is_ok());
}

TEST(SpirvInline, KeepsFunctionMemoryLifetimeOperations) {
  Builder builder;
  for (auto capability : array<Capability, 6>{
           Capability::Kernel, Capability::Addresses, Capability::Linkage,
           Capability::UntypedPointersKHR, Capability::VariableLengthArrayINTEL,
           Capability::UntypedVariableLengthArrayINTEL})
    builder.emit(Section::Capabilities, Op::Capability, capability);
  builder.string_instruction(Section::Extensions, Op::Extension, {},
                             "SPV_KHR_untyped_pointers"_str);
  builder.string_instruction(Section::Extensions, Op::Extension, {},
                             "SPV_INTEL_variable_length_array"_str);
  builder.emit(Section::MemoryModel, Op::MemoryModel,
               AddressingModel::Physical32, MemoryModel::OpenCL);
  auto void_type = builder.declare(Op::TypeVoid, {});
  auto integer = builder.integer(32);
  auto size = builder.constant(integer, 4, 32);
  auto pointer =
      builder.declare(Op::TypeUntypedPointerKHR, words(StorageClass::Function));
  auto signature = builder.declare(Op::TypeFunction, words(void_type));
  auto entry = builder.id(), helper = builder.id();
  builder.entry_point(ExecutionModel::Kernel, entry, "main"_str);
  builder.emit(Section::Functions, Op::Function, void_type, entry,
               FunctionControl::None, signature);
  builder.emit(Section::Functions, Op::Label, builder.id());
  builder.result(Section::Functions, Op::FunctionCall, void_type, helper);
  builder.emit(Section::Functions, Op::Return);
  builder.emit(Section::Functions, Op::FunctionEnd);
  builder.emit(Section::Functions, Op::Function, void_type, helper,
               FunctionControl::None, signature);
  builder.emit(Section::Functions, Op::Label, builder.id());
  auto state = builder.result(Section::Functions, Op::SaveMemoryINTEL, pointer);
  builder.result(Section::Functions, Op::UntypedVariableLengthArrayINTEL,
                 pointer, integer, size);
  builder.emit(Section::Functions, Op::RestoreMemoryINTEL, state);
  builder.emit(Section::Functions, Op::Return);
  builder.emit(Section::Functions, Op::FunctionEnd);
  auto module = builder.finish_module().unwrap();
  auto original = module.encode_words();
  auto report = spirvto::inline_functions(module).unwrap();
  EXPECT_EQ(report.calls_inlined, 0u);
  EXPECT_EQ(report.skipped_unsupported, 1u);
  EXPECT_EQ(module.encode_words(), original);
}

TEST(SpirvInline, BatchesDependentLeafCallsWithoutSplittingBlocks) {
  InlineModule source;
  auto value = source.argument;
  for (Word i = 0; i < 96; ++i)
    value = source.builder.result(Section::Functions, Op::FunctionCall,
                                  source.type, source.helper, value);
  source.end();
  source.simple_helper();
  auto module = source.finish();
  auto report = spirvto::inline_functions(module).unwrap();
  EXPECT_EQ(report.calls_inlined, 96u);
  EXPECT_EQ(report.direct_calls, 96u);
  EXPECT_EQ(report.instructions_added, 96u);
  EXPECT_EQ(inline_count(module, Op::FunctionCall), 0u);
  EXPECT_EQ(inline_count(module, Op::Label, source.entry.value), 1u);
  auto previous = value.value;
  for (Word i = 0; i < 96; ++i) {
    const auto *copy = module.definition(previous);
    ASSERT_NE(copy, nullptr);
    EXPECT_EQ(copy->op, Op::CopyObject);
    const auto *add = module.definition(copy->value(3));
    ASSERT_NE(add, nullptr);
    EXPECT_EQ(add->op, Op::FAdd);
    EXPECT_EQ(add->value(3), add->value(4));
    previous = add->value(3);
  }
  EXPECT_EQ(previous, source.argument.value);
  EXPECT_TRUE(Module::parse(module.encode_words()).is_ok());
}

TEST(SpirvInline, DirectGrowthBudgetAndIdentityCallsRemainBounded) {
  for (bool identity : array<bool, 2>{false, true}) {
    InlineModule source;
    for (Word i = 0; i < 64; ++i)
      source.call();
    source.end();
    auto parameter = source.begin_helper();
    source.return_value(identity ? parameter
                                 : source.builder.result(Section::Functions,
                                                         Op::FAdd, source.type,
                                                         parameter, parameter));
    auto module = source.finish();
    auto report =
        spirvto::inline_functions(module, {.max_growth = 40, .max_calls = 48})
            .unwrap();
    EXPECT_EQ(report.direct_calls, identity ? 48u : 40u);
    EXPECT_EQ(report.instructions_added, identity ? 0u : 40u);
    EXPECT_EQ(report.skipped_budget, identity ? 16u : 24u);
    EXPECT_EQ(inline_count(module, Op::FunctionCall), identity ? 16u : 24u);
  }
}

TEST(SpirvInline, RetainsStructuredCalleeInCallerHeader) {
  InlineModule source;
  auto &builder = source.builder;
  source.call();
  auto merge = builder.id();
  auto condition = builder.declare(Op::ConstantTrue, words(builder.boolean()));
  builder.emit(Section::Functions, Op::SelectionMerge, merge,
               SelectionControl::None);
  builder.emit(Section::Functions, Op::BranchConditional, condition, merge,
               merge);
  builder.emit(Section::Functions, Op::Label, merge);
  source.end();
  auto parameter = source.begin_helper();
  auto exit = builder.id();
  builder.emit(Section::Functions, Op::Branch, exit);
  builder.emit(Section::Functions, Op::Label, exit);
  source.return_value(parameter);
  auto module = source.finish();
  auto original = module.encode_words();
  auto report = spirvto::inline_functions(module).unwrap();
  EXPECT_EQ(report.skipped_control_flow, 1u);
  EXPECT_EQ(module.encode_words(), original);
}
