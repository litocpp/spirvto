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

struct RulesModule {
  Builder builder;
  Id entry;
  Vec<Id> interfaces;

  explicit RulesModule(bool physical_addresses = false) {
    builder.emit(Section::Capabilities, Op::Capability, Capability::Shader);
    if (physical_addresses) {
      builder.emit(Section::Capabilities, Op::Capability,
                   Capability::PhysicalStorageBufferAddresses);
      builder.emit(Section::Capabilities, Op::Capability, Capability::Int64);
      builder.string_instruction(Section::Extensions, Op::Extension, {},
                                 "SPV_KHR_physical_storage_buffer"_str);
    }
    builder.emit(Section::MemoryModel, Op::MemoryModel,
                 physical_addresses ? AddressingModel::PhysicalStorageBuffer64
                                    : AddressingModel::Logical,
                 MemoryModel::GLSL450);
    auto type = builder.declare(Op::TypeVoid, {});
    auto signature = builder.declare(Op::TypeFunction, words(type));
    entry = builder.id();
    builder.emit(Section::ExecutionModes, Op::ExecutionMode, entry,
                 ExecutionMode::LocalSize, 1u, 1u, 1u);
    builder.emit(Section::Functions, Op::Function, type, entry,
                 FunctionControl::None, signature);
    builder.emit(Section::Functions, Op::Label, builder.id());
  }

  auto input(Id type) -> Id {
    auto pointer = builder.pointer(type, StorageClass::Private);
    auto variable = builder.variable(pointer, StorageClass::Private);
    interfaces.push(Id(variable));
    return builder.result(Section::Functions, Op::Load, type, variable);
  }

  void store(Id type, Id value) {
    auto pointer = builder.pointer(type, StorageClass::Private);
    auto variable = builder.variable(pointer, StorageClass::Private);
    interfaces.push(Id(variable));
    builder.emit(Section::Functions, Op::Store, variable, value);
  }

  auto finish() -> Module {
    builder.emit(Section::Functions, Op::Return);
    builder.emit(Section::Functions, Op::FunctionEnd);
    builder.entry_point(ExecutionModel::GLCompute, entry, "main"_str,
                        interfaces.as_slice());
    return builder.finish_module().unwrap();
  }
};

static auto optimize_rules(Module &module) {
  spirvto::OptimizationOptions options;
  options.control_flow = false;
  options.inline_functions = false;
  return spirvto::optimize(module, options);
}

static auto rule_count(const Module &module, Op op) -> Word {
  Word result = 0;
  for (const auto &instruction : module.instructions())
    result += !instruction.erased && instruction.op == op;
  return result;
}

static auto rule_stores(const Module &module) -> Vec<Word> {
  Vec<Word> values;
  for (auto handle : module.ordered_instructions()) {
    auto *instruction = module.instruction(handle);
    if (instruction && instruction->op == Op::Store)
      values.push(Word(instruction->value(2)));
  }
  return values;
}

static auto integer_oracle(const Module &module, Word id, uint32_t input,
                           Word depth = 0) -> uint32_t {
  auto *instruction = module.definition(id);
  EXPECT_NE(instruction, nullptr);
  EXPECT_LT(depth, 16u);
  if (!instruction || depth >= 16)
    return 0;
  switch (instruction->op) {
  case Op::Constant:
  case Op::SpecConstant:
    return instruction->value(3);
  case Op::ConstantNull:
    return 0;
  case Op::Load:
    return input;
  case Op::CopyObject:
  case Op::Bitcast:
    return integer_oracle(module, instruction->value(3), input, depth + 1);
  case Op::IAdd:
    return integer_oracle(module, instruction->value(3), input, depth + 1) +
           integer_oracle(module, instruction->value(4), input, depth + 1);
  case Op::UDiv:
    return integer_oracle(module, instruction->value(3), input, depth + 1) /
           integer_oracle(module, instruction->value(4), input, depth + 1);
  case Op::UMod:
    return integer_oracle(module, instruction->value(3), input, depth + 1) %
           integer_oracle(module, instruction->value(4), input, depth + 1);
  case Op::BitwiseAnd:
    return integer_oracle(module, instruction->value(3), input, depth + 1) &
           integer_oracle(module, instruction->value(4), input, depth + 1);
  case Op::ShiftRightLogical:
    return integer_oracle(module, instruction->value(3), input, depth + 1) >>
           integer_oracle(module, instruction->value(4), input, depth + 1);
  case Op::IMul:
    return integer_oracle(module, instruction->value(3), input, depth + 1) *
           integer_oracle(module, instruction->value(4), input, depth + 1);
  case Op::ShiftLeftLogical:
    return integer_oracle(module, instruction->value(3), input, depth + 1)
           << integer_oracle(module, instruction->value(4), input, depth + 1);
  default:
    EXPECT_TRUE(false);
    return 0;
  }
}

TEST(SpirvRules, ScalarBitcastsPreserveBitsAndKeepNames) {
  RulesModule source;
  auto &builder = source.builder;
  auto unsigned_type = builder.integer(32);
  auto signed_type = builder.integer(32, true);
  auto float_type = builder.declare(Op::TypeFloat, words(32u));
  auto input = source.input(unsigned_type);
  auto identity =
      builder.result(Section::Functions, Op::Bitcast, unsigned_type, input);
  auto floating =
      builder.result(Section::Functions, Op::Bitcast, float_type, input);
  auto roundtrip =
      builder.result(Section::Functions, Op::Bitcast, unsigned_type, floating);
  auto chain =
      builder.result(Section::Functions, Op::Bitcast, signed_type, floating);
  builder.string_instruction(Section::Debug, Op::Name, words(floating),
                             "float_bits"_str);
  builder.string_instruction(Section::Debug, Op::Name, words(roundtrip),
                             "original_bits"_str);
  source.store(unsigned_type, identity);
  source.store(unsigned_type, roundtrip);
  source.store(signed_type, chain);
  auto module = source.finish();
  ASSERT_TRUE(optimize_rules(module).is_ok());
  auto stores = rule_stores(module);
  ASSERT_EQ(stores.len(), usize(3));
  EXPECT_EQ(stores[usize(0)], input.value);
  EXPECT_EQ(stores[usize(1)], input.value);
  auto *converted = module.definition(stores[usize(2)]);
  ASSERT_NE(converted, nullptr);
  EXPECT_EQ(converted->op, Op::Bitcast);
  EXPECT_EQ(converted->value(3), input.value);
  EXPECT_EQ(rule_count(module, Op::Bitcast), 1u);
  for (uint32_t bits :
       array<uint32_t, 8>{0u, 0x80000000u, 0x7f800000u, 0xff800000u,
                          0x7fc00001u, 1u, 0x007fffffu, 0xffffffffu})
    for (auto stored : stores)
      EXPECT_EQ(integer_oracle(module, stored, bits), bits);
  auto encoded = module.encode_words();
  ASSERT_TRUE(optimize_rules(module).is_ok());
  EXPECT_EQ(module.encode_words(), encoded);
}

TEST(SpirvRules, BitcastsKeepPointerUndefAndDecoratedBoundaries) {
  RulesModule source(true);
  auto &builder = source.builder;
  builder.emit(Section::Capabilities, Op::Capability, Capability::Float16);
  auto integer = builder.integer(32);
  auto floating = builder.declare(Op::TypeFloat, words(32u));
  auto input = source.input(integer);
  auto decorated =
      builder.result(Section::Functions, Op::Bitcast, floating, input);
  builder.emit(Section::Annotations, Op::Decorate, decorated,
               Decoration::RelaxedPrecision);
  auto back =
      builder.result(Section::Functions, Op::Bitcast, integer, decorated);
  source.store(integer, back);
  auto undefined = builder.declare(Op::Undef, words(integer));
  auto undefined_bits =
      builder.result(Section::Functions, Op::Bitcast, floating, undefined);
  source.store(floating, undefined_bits);
  auto pointer = builder.pointer(integer, StorageClass::PhysicalStorageBuffer);
  auto address = source.input(builder.integer(64));
  auto physical_pointer =
      builder.result(Section::Functions, Op::ConvertUToPtr, pointer, address);
  auto cast_pointer = builder.result(Section::Functions, Op::Bitcast, pointer,
                                     physical_pointer);
  auto pointed = builder.result(Section::Functions, Op::Load, integer,
                                cast_pointer, MemoryAccess::Aligned, 4u);
  source.store(integer, pointed);
  auto half = builder.declare(Op::TypeFloat, words(16u));
  auto half_input = source.input(half);
  auto widened =
      builder.result(Section::Functions, Op::FConvert, floating, half_input);
  auto narrowed =
      builder.result(Section::Functions, Op::FConvert, half, widened);
  source.store(half, narrowed);
  auto module = source.finish();
  ASSERT_TRUE(optimize_rules(module).is_ok());
  EXPECT_EQ(rule_count(module, Op::Bitcast), 4u);
  EXPECT_EQ(rule_count(module, Op::FConvert), 2u);
  EXPECT_EQ(module.definition(back.value)->value(3), decorated.value);
  EXPECT_EQ(module.definition(cast_pointer.value)->op, Op::Bitcast);
}

TEST(SpirvRules, MultiplyPowersOfTwoUsesOnlyScalar32Constants) {
  for (bool is_signed : array<bool, 2>{false, true}) {
    RulesModule source;
    auto &builder = source.builder;
    builder.emit(Section::Capabilities, Op::Capability, Capability::Int64);
    auto type = builder.integer(32, is_signed);
    auto input = source.input(type);
    for (uint32_t factor :
         array<uint32_t, 6>{0u, 1u, 2u, 8u, 0x80000000u, 3u}) {
      auto constant = builder.constant(type, factor, 32);
      auto product =
          builder.result(Section::Functions, Op::IMul, type, constant, input);
      source.store(type, product);
    }
    auto special = builder.declare(Op::SpecConstant, words(type, 4u));
    auto special_product =
        builder.result(Section::Functions, Op::IMul, type, input, special);
    source.store(type, special_product);
    auto wide = builder.integer(64, is_signed);
    auto wide_input = source.input(wide);
    auto wide_product =
        builder.result(Section::Functions, Op::IMul, wide, wide_input,
                       builder.constant(wide, 8u, 64));
    source.store(wide, wide_product);
    auto module = source.finish();
    ASSERT_TRUE(optimize_rules(module).is_ok());
    EXPECT_EQ(rule_count(module, Op::ShiftLeftLogical), 3u);
    EXPECT_EQ(rule_count(module, Op::IMul), 3u);
    auto stored = rule_stores(module);
    ASSERT_EQ(stored.len(), usize(8));
    for (uint32_t input_bits : array<uint32_t, 6>{
             0u, 1u, 0x80000000u, 0x7fffffffu, 0xffffffffu, 0x12345678u}) {
      usize index{};
      for (uint32_t factor :
           array<uint32_t, 7>{0u, 1u, 2u, 8u, 0x80000000u, 3u, 4u})
        EXPECT_EQ(integer_oracle(module, stored[index++], input_bits),
                  uint32_t(input_bits * factor));
    }
    EXPECT_EQ(module.definition(special_product.value)->op, Op::IMul);
    EXPECT_EQ(module.definition(wide_product.value)->op, Op::IMul);
  }
}

TEST(SpirvRules, InsertExtractHandlesDisjointAndNestedIndices) {
  RulesModule source;
  auto &builder = source.builder;
  auto scalar = builder.integer(32);
  auto vector = builder.declare(Op::TypeVector, words(scalar, 2u));
  auto structure = builder.declare(Op::TypeStruct, words(vector, scalar));
  auto original = source.input(structure);
  auto inserted = source.input(vector);
  auto composite = builder.result(Section::Functions, Op::CompositeInsert,
                                  structure, inserted, original, 0u);
  auto same = builder.result(Section::Functions, Op::CompositeExtract, vector,
                             composite, 0u);
  auto nested = builder.result(Section::Functions, Op::CompositeExtract, scalar,
                               composite, 0u, 1u);
  auto disjoint = builder.result(Section::Functions, Op::CompositeExtract,
                                 scalar, composite, 1u);
  auto scalar_input = source.input(scalar);
  auto partial_insert =
      builder.result(Section::Functions, Op::CompositeInsert, structure,
                     scalar_input, original, 0u, 1u);
  auto partial = builder.result(Section::Functions, Op::CompositeExtract,
                                vector, partial_insert, 0u);
  source.store(vector, same);
  source.store(scalar, nested);
  source.store(scalar, disjoint);
  source.store(vector, partial);
  auto module = source.finish();
  ASSERT_TRUE(optimize_rules(module).is_ok());
  auto stored = rule_stores(module);
  ASSERT_EQ(stored.len(), usize(4));
  EXPECT_EQ(stored[usize(0)], inserted.value);
  auto *nested_result = module.definition(stored[usize(1)]);
  ASSERT_NE(nested_result, nullptr);
  EXPECT_EQ(nested_result->op, Op::CompositeExtract);
  EXPECT_EQ(nested_result->value(3), inserted.value);
  EXPECT_EQ(nested_result->value(4), 1u);
  auto *disjoint_result = module.definition(stored[usize(2)]);
  ASSERT_NE(disjoint_result, nullptr);
  EXPECT_EQ(disjoint_result->value(3), original.value);
  EXPECT_EQ(disjoint_result->value(4), 1u);
  EXPECT_EQ(module.definition(partial.value)->value(3), partial_insert.value);
}

TEST(SpirvRules, ShuffleExtractAndConstantDynamicExtractUseOriginalVector) {
  RulesModule source;
  auto &builder = source.builder;
  auto scalar = builder.integer(32);
  auto vector = builder.declare(Op::TypeVector, words(scalar, 4u));
  auto left = source.input(vector);
  auto right = source.input(vector);
  auto shuffled = builder.result(Section::Functions, Op::VectorShuffle, vector,
                                 left, right, 7u, 0u, 5u, 2u);
  auto extracted = builder.result(Section::Functions, Op::CompositeExtract,
                                  scalar, shuffled, 2u);
  auto dynamic =
      builder.result(Section::Functions, Op::VectorExtractDynamic, scalar,
                     shuffled, builder.constant(scalar, 1u, 32));
  source.store(scalar, extracted);
  source.store(scalar, dynamic);
  auto module = source.finish();
  ASSERT_TRUE(optimize_rules(module).is_ok());
  EXPECT_EQ(rule_count(module, Op::VectorShuffle), 0u);
  EXPECT_EQ(rule_count(module, Op::VectorExtractDynamic), 0u);
  auto stored = rule_stores(module);
  ASSERT_EQ(stored.len(), usize(2));
  auto *first = module.definition(stored[usize(0)]);
  auto *second = module.definition(stored[usize(1)]);
  ASSERT_NE(first, nullptr);
  ASSERT_NE(second, nullptr);
  EXPECT_EQ(first->value(3), right.value);
  EXPECT_EQ(first->value(4), 1u);
  EXPECT_EQ(second->value(3), left.value);
  EXPECT_EQ(second->value(4), 0u);
}

TEST(SpirvRules, ConsecutiveShufflesAdjustDifferentVectorLengths) {
  for (bool on_left : array<bool, 2>{false, true}) {
    RulesModule source;
    auto &builder = source.builder;
    auto scalar = builder.integer(32);
    auto wide = builder.declare(Op::TypeVector, words(scalar, 4u));
    auto narrow = builder.declare(Op::TypeVector, words(scalar, 2u));
    auto first = source.input(wide);
    auto second = source.input(wide);
    auto feeder = builder.result(Section::Functions, Op::VectorShuffle, narrow,
                                 first, first, 3u, 0u);
    auto result = on_left
                      ? builder.result(Section::Functions, Op::VectorShuffle,
                                       wide, feeder, second, 1u, 0u, 5u, 3u)
                      : builder.result(Section::Functions, Op::VectorShuffle,
                                       wide, second, feeder, 5u, 4u, 3u, 1u);
    source.store(wide, result);
    auto module = source.finish();
    ASSERT_TRUE(optimize_rules(module).is_ok());
    EXPECT_EQ(rule_count(module, Op::VectorShuffle), 1u);
    auto *remaining = module.definition(rule_stores(module)[usize(0)]);
    ASSERT_NE(remaining, nullptr);
    EXPECT_EQ(remaining->op, Op::VectorShuffle);
    EXPECT_EQ(remaining->value(3), on_left ? first.value : second.value);
    EXPECT_EQ(remaining->value(4), on_left ? second.value : first.value);
    EXPECT_EQ(remaining->value(5), on_left ? 0u : 4u);
    EXPECT_EQ(remaining->value(6), on_left ? 3u : 7u);
    EXPECT_EQ(remaining->value(7), on_left ? 7u : 3u);
    EXPECT_EQ(remaining->value(8), on_left ? 5u : 1u);
  }
}

TEST(SpirvRules, ShuffleAndExtractKeepUndefOutOfBoundsAndThreeInputs) {
  RulesModule source;
  auto &builder = source.builder;
  auto scalar = builder.integer(32);
  auto vector = builder.declare(Op::TypeVector, words(scalar, 4u));
  auto first = source.input(vector);
  auto second = source.input(vector);
  auto third = source.input(vector);
  auto feeder = builder.result(Section::Functions, Op::VectorShuffle, vector,
                               first, second, 0u, 4u, 1u, 5u);
  auto three_inputs = builder.result(Section::Functions, Op::VectorShuffle,
                                     vector, feeder, third, 0u, 1u, 4u, 5u);
  source.store(vector, three_inputs);
  auto undefined = builder.result(Section::Functions, Op::VectorShuffle, vector,
                                  first, second, 0u, 0xffffffffu, 1u, 5u);
  auto undefined_extract = builder.result(
      Section::Functions, Op::CompositeExtract, scalar, undefined, 1u);
  source.store(scalar, undefined_extract);
  auto out_of_bounds =
      builder.result(Section::Functions, Op::VectorExtractDynamic, scalar,
                     first, builder.constant(scalar, 4u, 32));
  source.store(scalar, out_of_bounds);
  auto module = source.finish();
  ASSERT_TRUE(optimize_rules(module).is_ok());
  EXPECT_EQ(module.definition(three_inputs.value)->value(3), feeder.value);
  EXPECT_EQ(module.definition(undefined_extract.value)->value(3),
            undefined.value);
  EXPECT_EQ(module.definition(out_of_bounds.value)->op,
            Op::VectorExtractDynamic);
}

TEST(SpirvRules, AlignedOffsetsSeparateQuotientsAndRemainders) {
  for (bool sign : array<bool, 2>{false, true}) {
    RulesModule source;
    auto &b = source.builder;
    auto type = b.integer(32, sign);
    auto input = source.input(type);
    auto c = [&](Word n) { return b.constant(type, n, 32); };
    auto bounded = b.result(Section::Functions, Op::UMod, type, input, c(16));
    auto shifted =
        b.result(Section::Functions, Op::ShiftLeftLogical, type, bounded, c(4));
    auto masked =
        b.result(Section::Functions, Op::BitwiseAnd, type, c(15), input);
    for (auto base : array<Id, 3>{bounded, shifted, masked})
      for (Word divisor : array<Word, 3>{2u, 4u, 16u}) {
        auto sum = b.result(Section::Functions, Op::IAdd, type, c(32), base);
        for (auto op : array<Op, 2>{Op::UDiv, Op::UMod})
          source.store(type,
                       b.result(Section::Functions, op, type, sum, c(divisor)));
      }
    auto wrapped =
        b.result(Section::Functions, Op::IAdd, type, input, c(0xfffffff0u));
    source.store(type,
                 b.result(Section::Functions, Op::UMod, type, wrapped, c(16)));
    auto module = source.finish();
    auto before = Module::parse(module.encode_words()).unwrap();
    auto originals = rule_stores(before);
    auto report = optimize_rules(module).unwrap();
    EXPECT_GT(report.integers_rewritten, 0u);
    auto values = rule_stores(module);
    ASSERT_EQ(values.len(), originals.len());
    for (Word bits :
         array<Word, 12>{0u, 1u, 15u, 16u, 255u, 256u, 0x7fffffffu, 0x80000000u,
                         0xffffffe0u, 0xfffffff0u, 0xfffffff8u, 0xffffffffu})
      for (usize i{}; i < values.len(); ++i)
        EXPECT_EQ(integer_oracle(module, values[i], bits),
                  integer_oracle(before, originals[i], bits));
    for (Word bits = 0; bits < 512; ++bits)
      for (usize i{}; i < values.len(); ++i)
        EXPECT_EQ(integer_oracle(module, values[i], bits),
                  integer_oracle(before, originals[i], bits));
    for (usize i{}; i + usize(1) < values.len(); i += usize(2)) {
      auto quotient = module.definition(values[i]);
      ASSERT_NE(quotient, nullptr);
      EXPECT_EQ(quotient->op, Op::IAdd);
    }
    EXPECT_FALSE(optimize_rules(module).unwrap().integers_rewritten);
    EXPECT_TRUE(Module::parse(module.encode_words()).is_ok());
  }
}

TEST(SpirvRules, IntegerOffsetsPreserveWrapAndUnsupportedForms) {
  RulesModule source;
  auto &b = source.builder;
  auto type = b.integer(32);
  auto input = source.input(type);
  auto c = [&](Word n) { return b.constant(type, n, 32); };
  auto bounded = b.result(Section::Functions, Op::UMod, type, input, c(32));
  auto large_shift =
      b.result(Section::Functions, Op::ShiftLeftLogical, type, input, c(31));
  for (auto base : array<Id, 3>{input, large_shift, bounded}) {
    auto sum =
        b.result(Section::Functions, Op::IAdd, type, base, c(0xfffffff0u));
    source.store(type, b.result(Section::Functions, Op::UDiv, type, sum, c(2)));
  }
  auto sum = b.result(Section::Functions, Op::IAdd, type, bounded, c(16));
  source.store(type, b.result(Section::Functions, Op::UDiv, type, sum, c(7)));
  auto odd = b.result(Section::Functions, Op::IAdd, type, bounded, c(3));
  source.store(type, b.result(Section::Functions, Op::UDiv, type, odd, c(2)));
  auto decorated = b.result(Section::Functions, Op::UDiv, type, sum, c(2));
  b.emit(Section::Annotations, Op::Decorate, decorated,
         Decoration::RelaxedPrecision);
  source.store(type, decorated);
  for (Word width : array<Word, 2>{16u, 64u}) {
    auto other_type = b.integer(width);
    auto other = source.input(other_type);
    auto sixteen = b.constant(other_type, 16, width);
    auto two = b.constant(other_type, 2, width);
    auto value =
        b.result(Section::Functions, Op::IAdd, other_type, other, sixteen);
    source.store(other_type, b.result(Section::Functions, Op::UDiv, other_type,
                                      value, two));
  }
  auto module = source.finish();
  auto before = Module::parse(module.encode_words()).unwrap();
  auto originals = rule_stores(before);
  EXPECT_EQ(optimize_rules(module).unwrap().integers_rewritten, 0u);
  auto values = rule_stores(module);
  for (usize i{}; i < usize(5); ++i) {
    EXPECT_EQ(module.definition(values[i])->op, Op::UDiv);
    for (Word bits :
         array<Word, 6>{0u, 15u, 16u, 31u, 0xfffffff8u, 0xffffffffu})
      EXPECT_EQ(integer_oracle(module, values[i], bits),
                integer_oracle(before, originals[i], bits));
  }
}
