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

static auto local_optimize(Module &module) {
  spirvto::OptimizationOptions options;
  options.control_flow = false;
  options.inline_functions = false;
  options.global_cse = false;
  return spirvto::optimize(module, options);
}

struct OptModule {
  Builder builder;
  Id void_type;
  Id function_type;
  Id entry;
  Id block;

  explicit OptModule(Word generator = 0) : builder({.generator = generator}) {
    builder.emit(Section::Capabilities, Op::Capability, Capability::Shader);
    builder.emit(Section::MemoryModel, Op::MemoryModel,
                 AddressingModel::Logical, MemoryModel::GLSL450);
    void_type = builder.declare(Op::TypeVoid, {});
    function_type = builder.declare(Op::TypeFunction, words(void_type));
    entry = builder.id();
    builder.entry_point(ExecutionModel::GLCompute, entry, "main"_str);
    builder.emit(Section::ExecutionModes, Op::ExecutionMode, entry,
                 ExecutionMode::LocalSize, 32u, 1u, 1u);
    builder.emit(Section::Functions, Op::Function, void_type, entry,
                 FunctionControl::None, function_type);
    block = builder.id();
    builder.emit(Section::Functions, Op::Label, block);
  }
  auto input(Id type) -> Id {
    auto pointer = builder.pointer(type, StorageClass::Private);
    auto variable = builder.variable(pointer, StorageClass::Private);
    return builder.result(Section::Functions, Op::Load, type, variable);
  }
  void store(Id type, Id value) {
    auto pointer = builder.pointer(type, StorageClass::Private);
    auto variable = builder.variable(pointer, StorageClass::Private);
    builder.emit(Section::Functions, Op::Store, variable, value);
  }
  void end() {
    builder.emit(Section::Functions, Op::Return);
    builder.emit(Section::Functions, Op::FunctionEnd);
  }
  auto finish() -> Module {
    end();
    return builder.finish_module().unwrap();
  }
};

static auto count(const Module &module, Op op) -> Word {
  Word result = 0;
  for (const auto &instruction : module.instructions())
    result += !instruction.erased && instruction.op == op;
  return result;
}

static auto stores(const Module &module) -> Vec<Word> {
  Vec<Word> result;
  for (const auto &instruction : module.instructions())
    if (!instruction.erased && instruction.op == Op::Store)
      result.push(Word(instruction.value(2)));
  return result;
}

static auto bits(const Module &module, Word id) -> uint64_t {
  const auto *instruction = module.definition(id);
  EXPECT_NE(instruction, nullptr);
  if (!instruction)
    return ~uint64_t(0);
  EXPECT_EQ(instruction->op, Op::Constant);
  if (instruction->op != Op::Constant)
    return ~uint64_t(0);
  uint64_t result = instruction->value(3);
  if (instruction->count == 5)
    result |= uint64_t(instruction->value(4)) << 32;
  const auto *type = module.definition(instruction->type);
  if (type && type->op == Op::TypeInt && type->value(2) < 64)
    result &= (uint64_t(1) << type->value(2)) - 1;
  return result;
}

TEST(SpirvModule, OwnsEncodingAndSharesReflection) {
  OptModule source(0xffff);
  source.end();
  auto original = source.builder.finish().unwrap();
  auto module = Module::from_bytes(original.as_slice()).unwrap();
  EXPECT_EQ(module.encode(), original);
  EXPECT_EQ(source.builder.finish_module().unwrap().encode(), original);
  original.clear();
  EXPECT_EQ(module.generator(), 0xffffu);
  auto reflection = spirvto::reflect(module);
  ASSERT_TRUE(reflection.is_ok());
  EXPECT_EQ(reflection->entry_point.as_str(), "main"_str);
  EXPECT_EQ(reflection->execution_model, ExecutionModel::GLCompute);
  auto encoded = module.encode_words();
  auto reparsed = Module::parse(encoded.as_slice());
  ASSERT_TRUE(reparsed.is_ok());
  EXPECT_EQ(reparsed->encode_words(), encoded);
}

TEST(SpirvModule, RejectsBrokenStructureAndReferencedErase) {
  auto bad_header = words(0u, Version, 0u, 1u, 0u);
  auto bad = Module::parse(bad_header.as_slice());
  ASSERT_TRUE(bad.is_err());
  EXPECT_EQ(bad.unwrap_err().kind, spirvto::ErrorKind::InvalidHeader);

  OptModule source;
  auto type = source.builder.integer(32);
  auto value = source.input(type);
  source.store(type, value);
  auto module = source.finish();
  auto encoded = module.encode_words();
  encoded.push(Word((4u << 16) | Word(Op::IAdd)));
  EXPECT_TRUE(Module::parse(encoded.as_slice()).is_err());
  auto position = module.definition_index(value.value);
  ASSERT_TRUE(position.is_some());
  auto erased = module.erase(*position);
  ASSERT_TRUE(erased.is_err());
  EXPECT_EQ(erased.unwrap_err().kind, spirvto::ErrorKind::ReferencedId);
  EXPECT_NE(module.definition(value.value), nullptr);
}

TEST(SpirvModule, RewritesRepeatedUsesButKeepsSpecializationLiteralIndices) {
  OptModule source;
  auto &builder = source.builder;
  auto type = builder.integer(32);
  auto first = builder.declare(Op::SpecConstant, words(type, 7u));
  auto second = builder.declare(Op::SpecConstant, words(type, 9u));
  ASSERT_LT(first.value, 16u);
  auto vector = builder.declare(Op::TypeVector, words(type, 16u));
  auto elements = words(vector);
  for (Word i = 0; i < 16; ++i)
    elements.push(Word(first.value));
  auto composite =
      builder.declare(Op::SpecConstantComposite, rstd::move(elements));
  auto extract =
      builder.declare(Op::SpecConstantOp, words(type, Op::CompositeExtract,
                                                composite, first.value));
  source.store(type, extract);
  auto module = source.finish();
  EXPECT_EQ(module.uses(first.value).len(), usize(16));
  auto replaced = module.replace_all_uses(first.value, second.value);
  ASSERT_TRUE(replaced.is_ok());
  EXPECT_TRUE(replaced.unwrap());
  EXPECT_TRUE(module.uses(first.value).is_empty());
  EXPECT_EQ(module.uses(second.value).len(), usize(16));
  const auto *instruction = module.definition(extract.value);
  ASSERT_NE(instruction, nullptr);
  EXPECT_EQ(instruction->value(5), first.value);
  auto position = module.definition_index(first.value);
  ASSERT_TRUE(position.is_some());
  EXPECT_TRUE(module.erase(*position).is_ok());
  EXPECT_TRUE(Module::parse(module.encode_words()).is_ok());
}

TEST(SpirvModule, EncodesAndInternsSignedSmallConstantsWithSignExtension) {
  for (Word width : array<Word, 2>{8u, 16u}) {
    OptModule source;
    auto signed_type = source.builder.integer(width, true);
    auto unsigned_type = source.builder.integer(width);
    uint64_t mask = (uint64_t(1) << width) - 1;
    auto built_signed = source.builder.constant(signed_type, mask, width);
    auto built_unsigned = source.builder.constant(unsigned_type, mask, width);
    auto module = source.finish();
    EXPECT_EQ(module.definition(built_signed.value)->value(3), 0xffffffffu);
    EXPECT_EQ(module.definition(built_unsigned.value)->value(3), Word(mask));
    EXPECT_EQ(module.constant(signed_type.value, mask, width).unwrap(),
              built_signed.value);
    auto negative =
        module.constant(signed_type.value, mask - 6, width).unwrap();
    auto positive =
        module.constant(unsigned_type.value, mask - 6, width).unwrap();
    EXPECT_EQ(module.definition(negative)->value(3), 0xfffffff9u);
    EXPECT_EQ(module.definition(positive)->value(3), Word(mask - 6));
    EXPECT_EQ(module.constant(signed_type.value, mask - 6, width).unwrap(),
              negative);
    auto reparsed = Module::parse(module.encode_words()).unwrap();
    EXPECT_EQ(reparsed.constant(signed_type.value, mask - 6, width).unwrap(),
              negative);
  }
}

TEST(SpirvOpt, IntegerFoldingRespectsEveryWidth) {
  for (Word width : array<Word, 4>{8u, 16u, 32u, 64u}) {
    OptModule source;
    auto &builder = source.builder;
    auto type = builder.integer(width);
    uint64_t mask = width == 64 ? ~uint64_t(0) : (uint64_t(1) << width) - 1;
    auto zero = builder.constant(type, 0, width);
    auto one = builder.constant(type, 1, width);
    auto two = builder.constant(type, 2, width);
    auto maximum = builder.constant(type, mask, width);
    source.store(
        type, builder.result(Section::Functions, Op::IAdd, type, maximum, one));
    source.store(type,
                 builder.result(Section::Functions, Op::ISub, type, zero, one));
    source.store(
        type, builder.result(Section::Functions, Op::IMul, type, maximum, two));
    source.store(type, builder.result(Section::Functions, Op::ShiftLeftLogical,
                                      type, maximum, one));
    auto module = source.finish();
    auto optimized = local_optimize(module);
    ASSERT_TRUE(optimized.is_ok());
    auto outputs = stores(module);
    ASSERT_EQ(outputs.len(), usize(4));
    EXPECT_EQ(bits(module, outputs[usize(0)]), uint64_t(0));
    EXPECT_EQ(bits(module, outputs[usize(1)]), mask);
    EXPECT_EQ(bits(module, outputs[usize(2)]), mask - 1);
    EXPECT_EQ(bits(module, outputs[usize(3)]), mask - 1);
    EXPECT_EQ(count(module, Op::IAdd), 0u);
    EXPECT_EQ(count(module, Op::ISub), 0u);
    EXPECT_EQ(count(module, Op::IMul), 0u);
  }
}

TEST(SpirvOpt, SignedDivisionAndRemaindersAvoidHostOverflow) {
  for (Word width : array<Word, 4>{8u, 16u, 32u, 64u}) {
    OptModule source;
    auto &builder = source.builder;
    auto type = builder.integer(width, true);
    uint64_t mask = width == 64 ? ~uint64_t(0) : (uint64_t(1) << width) - 1;
    auto negative_seven = builder.constant(type, mask - 6, width);
    auto three = builder.constant(type, 3, width);
    for (auto opcode : array<Op, 3>{Op::SDiv, Op::SRem, Op::SMod})
      source.store(type, builder.result(Section::Functions, opcode, type,
                                        negative_seven, three));
    auto module = source.finish();
    ASSERT_TRUE(local_optimize(module).is_ok());
    auto outputs = stores(module);
    ASSERT_EQ(outputs.len(), usize(3));
    EXPECT_EQ(bits(module, outputs[usize(0)]), mask - 1);
    EXPECT_EQ(bits(module, outputs[usize(1)]), mask);
    EXPECT_EQ(bits(module, outputs[usize(2)]), uint64_t(2));
  }
}

TEST(SpirvOpt, KeepsUndefinedDivisionAndOvershifts) {
  for (Word width : array<Word, 4>{8u, 16u, 32u, 64u}) {
    OptModule source;
    auto &builder = source.builder;
    auto type = builder.integer(width, true);
    uint64_t mask = width == 64 ? ~uint64_t(0) : (uint64_t(1) << width) - 1;
    auto minimum = builder.constant(type, uint64_t(1) << (width - 1), width);
    auto minus_one = builder.constant(type, mask, width);
    auto zero = builder.constant(type, 0, width);
    auto shift = builder.constant(type, width, width);
    auto overflow =
        builder.result(Section::Functions, Op::SDiv, type, minimum, minus_one);
    auto divide_zero =
        builder.result(Section::Functions, Op::SDiv, type, minimum, zero);
    auto overshift = builder.result(Section::Functions, Op::ShiftLeftLogical,
                                    type, minimum, shift);
    source.store(type, overflow);
    source.store(type, divide_zero);
    source.store(type, overshift);
    auto module = source.finish();
    ASSERT_TRUE(local_optimize(module).is_ok());
    EXPECT_EQ(stores(module), words(overflow, divide_zero, overshift));
    EXPECT_EQ(count(module, Op::SDiv), 2u);
    EXPECT_EQ(count(module, Op::ShiftLeftLogical), 1u);
  }
}

TEST(SpirvOpt, ArithmeticShiftSignExtendsAtTheDeclaredWidth) {
  for (Word width : array<Word, 4>{8u, 16u, 32u, 64u}) {
    OptModule source;
    auto &builder = source.builder;
    auto type = builder.integer(width, true);
    uint64_t mask = width == 64 ? ~uint64_t(0) : (uint64_t(1) << width) - 1;
    auto negative_four = builder.constant(type, mask - 3, width);
    auto one = builder.constant(type, 1, width);
    source.store(type,
                 builder.result(Section::Functions, Op::ShiftRightArithmetic,
                                type, negative_four, one));
    auto module = source.finish();
    ASSERT_TRUE(local_optimize(module).is_ok());
    auto outputs = stores(module);
    ASSERT_EQ(outputs.len(), usize(1));
    EXPECT_EQ(bits(module, outputs[usize(0)]), mask - 1);
  }
}

TEST(SpirvOpt, SpecializationDefaultsAreNotOrdinaryConstants) {
  OptModule source;
  auto &builder = source.builder;
  auto type = builder.integer(32);
  auto x = source.input(type);
  auto parameter = builder.declare(Op::SpecConstant, words(type, 0u));
  builder.emit(Section::Annotations, Op::Decorate, parameter,
               Decoration::SpecId, 7u);
  auto result =
      builder.result(Section::Functions, Op::IAdd, type, x, parameter);
  source.store(type, result);
  auto module = source.finish();
  ASSERT_TRUE(local_optimize(module).is_ok());
  EXPECT_EQ(stores(module), words(result));
  EXPECT_EQ(count(module, Op::SpecConstant), 1u);
  EXPECT_EQ(count(module, Op::IAdd), 1u);
  EXPECT_EQ(count(module, Op::Decorate), 1u);
}

TEST(SpirvOpt, ReplacesCopyChainsWithoutRewritingLiterals) {
  OptModule source;
  auto &builder = source.builder;
  auto type = builder.integer(32);
  auto value = source.input(type);
  auto zero = builder.constant(type, 0, 32);
  auto sum = builder.result(Section::Functions, Op::IAdd, type, value, zero);
  auto first = builder.result(Section::Functions, Op::CopyObject, type, sum);
  auto second = builder.result(Section::Functions, Op::CopyObject, type, first);
  auto string = builder.id();
  builder.string_instruction(Section::Debug, Op::String, words(string),
                             "test"_str);
  builder.emit(Section::Functions, Op::Line, string, second.value,
               second.value);
  source.store(type, second);
  auto literal = builder.constant(type, second.value, 32);
  source.store(type, literal);
  auto module = source.finish();
  ASSERT_TRUE(local_optimize(module).is_ok());
  EXPECT_EQ(stores(module), words(value, literal));
  EXPECT_EQ(bits(module, literal.value), uint64_t(second.value));
  EXPECT_EQ(count(module, Op::CopyObject), 0u);
  for (const auto &instruction : module.instructions())
    if (!instruction.erased && instruction.op == Op::Line) {
      EXPECT_EQ(instruction.value(1), string.value);
      EXPECT_EQ(instruction.value(2), second.value);
      EXPECT_EQ(instruction.value(3), second.value);
    }
}

TEST(SpirvOpt, EliminatesOnlyWithinTheSameBlock) {
  OptModule source;
  auto &builder = source.builder;
  auto type = builder.integer(32);
  auto x = source.input(type), y = source.input(type);
  auto first = builder.result(Section::Functions, Op::IAdd, type, x, y);
  auto second = builder.result(Section::Functions, Op::IAdd, type, x, y);
  source.store(type, first);
  source.store(type, second);
  auto next = builder.id();
  builder.emit(Section::Functions, Op::Branch, next);
  builder.emit(Section::Functions, Op::Label, next);
  auto third = builder.result(Section::Functions, Op::IAdd, type, x, y);
  source.store(type, third);
  auto module = source.finish();
  auto optimized = local_optimize(module);
  ASSERT_TRUE(optimized.is_ok());
  EXPECT_EQ(count(module, Op::IAdd), 2u);
  EXPECT_EQ(stores(module), words(first, first, third));
  EXPECT_EQ(optimized->commoned, 1u);
}

TEST(SpirvOpt, UpdatesForwardPhiUsesWhenRemovingBackedgeCopies) {
  OptModule source;
  auto &builder = source.builder;
  auto type = builder.integer(32);
  auto initial = source.input(type);
  auto condition = source.input(builder.boolean());
  auto one = builder.constant(type, 1, 32);
  auto header = builder.id(), body = builder.id(), continuation = builder.id();
  auto exit = builder.id(), phi = builder.id(), copy = builder.id();
  builder.emit(Section::Functions, Op::Branch, header);
  builder.emit(Section::Functions, Op::Label, header);
  builder.emit(Section::Functions, Op::Phi, type, phi, initial, source.block,
               copy, continuation);
  builder.emit(Section::Functions, Op::LoopMerge, exit, continuation,
               LoopControl::None);
  builder.emit(Section::Functions, Op::BranchConditional, condition, body,
               exit);
  builder.emit(Section::Functions, Op::Label, body);
  auto next = builder.result(Section::Functions, Op::IAdd, type, phi, one);
  builder.emit(Section::Functions, Op::Branch, continuation);
  builder.emit(Section::Functions, Op::Label, continuation);
  builder.emit(Section::Functions, Op::CopyObject, type, copy, next);
  builder.emit(Section::Functions, Op::Branch, header);
  builder.emit(Section::Functions, Op::Label, exit);
  source.store(type, phi);
  auto module = source.finish();
  ASSERT_EQ(module.uses(copy.value).len(), usize(1));
  ASSERT_TRUE(local_optimize(module).is_ok());
  EXPECT_EQ(module.definition(copy.value), nullptr);
  const auto *remaining = module.definition(phi.value);
  ASSERT_NE(remaining, nullptr);
  EXPECT_EQ(remaining->value(3), initial.value);
  EXPECT_EQ(remaining->value(4), source.block.value);
  EXPECT_EQ(remaining->value(5), next.value);
  EXPECT_EQ(remaining->value(6), continuation.value);
  EXPECT_EQ(module.uses(next.value).len(), usize(1));
  EXPECT_EQ(count(module, Op::Phi), 1u);
  EXPECT_EQ(count(module, Op::LoopMerge), 1u);
  EXPECT_TRUE(Module::parse(module.encode_words()).is_ok());
}

TEST(SpirvOpt, CompositeExtractionPreservesElementTypes) {
  OptModule source;
  auto &builder = source.builder;
  auto type = builder.integer(32);
  auto vector = builder.declare(Op::TypeVector, words(type, 2u));
  auto x = source.input(type), y = source.input(type);
  auto pair =
      builder.result(Section::Functions, Op::CompositeConstruct, vector, x, y);
  auto element =
      builder.result(Section::Functions, Op::CompositeExtract, type, pair, 1u);
  source.store(type, element);
  auto seven = builder.constant(type, 7, 32);
  auto nine = builder.constant(type, 9, 32);
  auto constant_pair =
      builder.declare(Op::ConstantComposite, words(vector, seven, nine));
  source.store(type, builder.result(Section::Functions, Op::CompositeExtract,
                                    type, constant_pair, 0u));
  auto module = source.finish();
  ASSERT_TRUE(local_optimize(module).is_ok());
  EXPECT_EQ(stores(module), words(y, seven));
  EXPECT_EQ(count(module, Op::CompositeExtract), 0u);
  EXPECT_EQ(count(module, Op::CompositeConstruct), 0u);

  OptModule malformed;
  auto &other = malformed.builder;
  auto integer = other.integer(32);
  auto floating = other.declare(Op::TypeFloat, words(32u));
  auto vector_type = other.declare(Op::TypeVector, words(integer, 2u));
  auto input = malformed.input(integer);
  auto composite = other.result(Section::Functions, Op::CompositeConstruct,
                                vector_type, input, input);
  auto wrong_type = other.result(Section::Functions, Op::CompositeExtract,
                                 floating, composite, 0u);
  malformed.store(floating, wrong_type);
  auto untyped = malformed.finish();
  ASSERT_TRUE(local_optimize(untyped).is_ok());
  EXPECT_EQ(stores(untyped), words(wrong_type));
  EXPECT_EQ(count(untyped, Op::CompositeExtract), 1u);
}

TEST(SpirvOpt, HandlesMixedVectorConstructionAndIdentityShuffle) {
  OptModule source;
  auto &builder = source.builder;
  auto type = builder.integer(32);
  auto pair_type = builder.declare(Op::TypeVector, words(type, 2u));
  auto vector_type = builder.declare(Op::TypeVector, words(type, 4u));
  auto x = source.input(type), y = source.input(type);
  auto pair = builder.result(Section::Functions, Op::CompositeConstruct,
                             pair_type, x, y);
  auto mixed = builder.result(Section::Functions, Op::CompositeConstruct,
                              vector_type, pair, x, y);
  source.store(type, builder.result(Section::Functions, Op::CompositeExtract,
                                    type, mixed, 2u));
  source.store(type, builder.result(Section::Functions, Op::CompositeExtract,
                                    type, mixed, 1u));
  auto identity = builder.result(Section::Functions, Op::VectorShuffle,
                                 vector_type, mixed, mixed, 0u, 1u, 2u, 3u);
  auto reordered = builder.result(Section::Functions, Op::VectorShuffle,
                                  vector_type, mixed, mixed, 2u, 3u, 0u, 1u);
  source.store(vector_type, identity);
  source.store(vector_type, reordered);
  auto module = source.finish();
  ASSERT_TRUE(local_optimize(module).is_ok());
  EXPECT_EQ(stores(module), words(x, y, mixed, reordered));
  EXPECT_EQ(count(module, Op::CompositeExtract), 0u);
  EXPECT_EQ(count(module, Op::VectorShuffle), 1u);
}

TEST(SpirvOpt, RetainsDecorationsAndFloatingPointArithmetic) {
  OptModule source;
  auto &builder = source.builder;
  auto integer = builder.integer(32);
  auto input = source.input(integer);
  auto copy =
      builder.result(Section::Functions, Op::CopyObject, integer, input);
  builder.emit(Section::Annotations, Op::Decorate, copy,
               Decoration::RelaxedPrecision);
  source.store(integer, copy);
  auto floating = builder.declare(Op::TypeFloat, words(32u));
  auto x = source.input(floating), y = source.input(floating);
  auto first = builder.result(Section::Functions, Op::FAdd, floating, x, y);
  auto second = builder.result(Section::Functions, Op::FAdd, floating, x, y);
  builder.emit(Section::Annotations, Op::Decorate, first,
               Decoration::NoContraction);
  source.store(floating, first);
  source.store(floating, second);
  auto module = source.finish();
  ASSERT_TRUE(local_optimize(module).is_ok());
  EXPECT_EQ(stores(module), words(copy, first, second));
  EXPECT_EQ(count(module, Op::Decorate), 2u);
  EXPECT_EQ(count(module, Op::CopyObject), 1u);
  EXPECT_EQ(count(module, Op::FAdd), 2u);
}

TEST(SpirvOpt, PreservesEffectsAndTheirReferencedValues) {
  OptModule source;
  auto &builder = source.builder;
  auto type = builder.integer(32);
  auto x = source.input(type), y = source.input(type);
  auto dead = builder.result(Section::Functions, Op::IMul, type, x, y);
  auto used = builder.result(Section::Functions, Op::IAdd, type, x, y);
  auto shared_type = builder.pointer(type, StorageClass::Workgroup);
  auto shared = builder.variable(shared_type, StorageClass::Workgroup);
  auto scope = builder.constant(type, Word(Scope::Workgroup), 32);
  auto semantics = builder.constant(type, Word(MemorySemantics::None), 32);
  builder.result(Section::Functions, Op::AtomicIAdd, type, shared, scope,
                 semantics, used);
  builder.emit(Section::Functions, Op::ControlBarrier, scope, scope, semantics);
  source.store(type, x);
  auto function = builder.id();
  builder.result(Section::Functions, Op::FunctionCall, type, function);
  auto imported = builder.id();
  builder.string_instruction(Section::Imports, Op::ExtInstImport,
                             words(imported), "Unknown.effect"_str);
  builder.result(Section::Functions, Op::ExtInst, type, imported, 42u, used);
  source.end();
  auto signature = builder.declare(Op::TypeFunction, words(type));
  builder.emit(Section::Functions, Op::Function, type, function,
               FunctionControl::None, signature);
  builder.emit(Section::Functions, Op::Label, builder.id());
  builder.emit(Section::Functions, Op::ReturnValue,
               builder.constant(type, 0, 32));
  builder.emit(Section::Functions, Op::FunctionEnd);
  auto module = builder.finish_module().unwrap();
  ASSERT_TRUE(local_optimize(module).is_ok());
  EXPECT_EQ(module.definition(dead.value), nullptr);
  EXPECT_NE(module.definition(used.value), nullptr);
  EXPECT_EQ(count(module, Op::Load), 2u);
  EXPECT_EQ(count(module, Op::Store), 1u);
  EXPECT_EQ(count(module, Op::AtomicIAdd), 1u);
  EXPECT_EQ(count(module, Op::ControlBarrier), 1u);
  EXPECT_EQ(count(module, Op::FunctionCall), 1u);
  EXPECT_EQ(count(module, Op::ExtInst), 1u);
}

TEST(SpirvOpt, PreservesAmdMetadataAndIsIdempotent) {
  Builder builder({.generator = 0xffff});
  builder.emit(Section::Capabilities, Op::Capability, Capability::Kernel);
  builder.emit(Section::Capabilities, Op::Capability, Capability::Addresses);
  builder.emit(Section::MemoryModel, Op::MemoryModel,
               AddressingModel::Physical64, MemoryModel::OpenCL);
  auto void_type = builder.declare(Op::TypeVoid, {});
  auto type = builder.integer(32);
  auto pointer_type = builder.pointer(type, StorageClass::CrossWorkgroup);
  auto signature =
      builder.declare(Op::TypeFunction, words(void_type, pointer_type, type));
  auto entry = builder.id(), pointer = builder.id(), x = builder.id();
  builder.entry_point(ExecutionModel::Kernel, entry, "kernel"_str);
  builder.emit(Section::ExecutionModes, Op::ExecutionMode, entry,
               ExecutionMode::LocalSize, 32u, 1u, 1u);
  builder.emit(Section::Functions, Op::Function, void_type, entry,
               FunctionControl::None, signature);
  builder.emit(Section::Functions, Op::FunctionParameter, pointer_type,
               pointer);
  builder.emit(Section::Functions, Op::FunctionParameter, type, x);
  builder.emit(Section::Functions, Op::Label, builder.id());
  auto zero = builder.constant(type, 0, 32);
  auto sum = builder.result(Section::Functions, Op::IAdd, type, x, zero);
  builder.emit(Section::Functions, Op::Store, pointer, sum);
  builder.emit(Section::Functions, Op::Return);
  builder.emit(Section::Functions, Op::FunctionEnd);
  auto aux = builder.id(), name = builder.id(), value = builder.id();
  builder.string_instruction(Section::Extensions, Op::Extension, {},
                             "SPV_KHR_non_semantic_info"_str);
  builder.string_instruction(Section::Imports, Op::ExtInstImport, words(aux),
                             "NonSemantic.AuxData"_str);
  builder.string_instruction(Section::Debug, Op::String, words(name),
                             "amdgpu-flat-work-group-size"_str);
  builder.string_instruction(Section::Debug, Op::String, words(value),
                             "32,32"_str);
  auto attribute = builder.result(Section::Functions, Op::ExtInst, void_type,
                                  aux, 1u, entry, name, value);
  auto module = builder.finish_module().unwrap();
  auto initial_modes = Vec<Word>();
  for (const auto &instruction : module.instructions())
    if (instruction.op == Op::ExecutionMode)
      initial_modes = instruction.words.clone();
  ASSERT_TRUE(local_optimize(module).is_ok());
  EXPECT_EQ(module.generator(), 0xffffu);
  EXPECT_NE(module.definition(attribute.value), nullptr);
  EXPECT_EQ(count(module, Op::ExtInstImport), 1u);
  EXPECT_EQ(count(module, Op::ExtInst), 1u);
  EXPECT_EQ(count(module, Op::EntryPoint), 1u);
  EXPECT_EQ(count(module, Op::FunctionParameter), 2u);
  EXPECT_EQ(count(module, Op::String), 2u);
  for (const auto &instruction : module.instructions())
    if (!instruction.erased && instruction.op == Op::ExecutionMode)
      EXPECT_EQ(instruction.words, initial_modes);
  auto first = module.encode_words();
  auto second = local_optimize(module);
  ASSERT_TRUE(second.is_ok());
  EXPECT_EQ(module.encode_words(), first);
  EXPECT_EQ(second->folded, 0u);
  EXPECT_EQ(second->commoned, 0u);
  EXPECT_EQ(second->dead, 0u);
  auto reparsed = Module::parse(first.as_slice());
  ASSERT_TRUE(reparsed.is_ok());
  EXPECT_EQ(reparsed->encode_words(), first);
  auto reflection = spirvto::reflect(module);
  ASSERT_TRUE(reflection.is_ok());
  EXPECT_EQ(reflection->entry_point.as_str(), "kernel"_str);
  EXPECT_EQ(reflection->execution_model, ExecutionModel::Kernel);
}
