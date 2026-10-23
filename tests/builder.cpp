#include <rstd/test/gtest.hpp>
import rstd;
import spirvto;

using namespace rstd::prelude;
using namespace rstd::literals;
using rstd::vec::Vec;
using spirvto::Builder;
using spirvto::BuildErrorKind;
using spirvto::Section;
using spirvto::spv::Op;

static auto decode(slice<uint8_t> bytes) -> Vec<uint32_t> {
  Vec<uint32_t> result;
  for (usize i{}; i < bytes.len(); i += usize(4)) {
    uint32_t value = 0;
    for (uint32_t byte = 0; byte < 4; ++byte)
      value |= uint32_t(bytes[i + usize(byte)]) << (byte * 8);
    result.push(uint32_t(value));
  }
  return result;
}

TEST(Builder, GrammarResultPositions) {
  const auto *type = spirvto::instruction_info(Op::TypeInt);
  ASSERT_TRUE(type != nullptr);
  EXPECT_EQ(type->result, 0u);
  EXPECT_EQ(type->result_type, spirvto::absent_operand);
  const auto *constant = spirvto::instruction_info(Op::Constant);
  ASSERT_TRUE(constant != nullptr);
  EXPECT_EQ(constant->result, 1u);
  EXPECT_EQ(constant->result_type, 0u);
  EXPECT_EQ(spirvto::instruction_info(Op::Store)->result,
            spirvto::absent_operand);
  EXPECT_TRUE(spirvto::instruction_info(Op(0xffff)) == nullptr);
}

TEST(Builder, UniquesDeclarationsAndEncodesConstantWords) {
  Builder builder({.generator = 42});
  auto type = builder.integer(64);
  EXPECT_EQ(type, builder.integer(64));
  auto value = builder.constant(type, 0x0123456789abcdefull, 64);
  EXPECT_EQ(value, builder.constant(type, 0x0123456789abcdefull, 64));
  auto binary = builder.finish();
  ASSERT_TRUE(binary.is_ok());
  auto bytes = rstd::move(binary).unwrap();
  EXPECT_EQ(bytes[usize(0)], uint8_t(3));
  EXPECT_EQ(bytes[usize(1)], uint8_t(2));
  EXPECT_EQ(bytes[usize(2)], uint8_t(35));
  EXPECT_EQ(bytes[usize(3)], uint8_t(7));
  auto code = decode(bytes.as_slice());
  EXPECT_EQ(code,
            spirvto::words(spirvto::spv::MagicNumber, spirvto::spv::Version,
                           42u, 3u, 0u, (4u << 16) | uint32_t(Op::TypeInt),
                           type, 64u, 0u, (5u << 16) | uint32_t(Op::Constant),
                           type, value, 0x89abcdefu, 0x01234567u));
}

TEST(Builder, OrdersSectionsAndReflectsComputeEntry) {
  using namespace spirvto::spv;
  Builder builder;
  auto entry = builder.id();
  auto block = builder.id();
  auto void_type = builder.declare(Op::TypeVoid, {});
  auto function_type =
      builder.declare(Op::TypeFunction, spirvto::words(void_type));
  builder.emit(Section::Functions, Op::Function, void_type, entry,
               FunctionControl::None, function_type);
  builder.emit(Section::Functions, Op::Label, block);
  builder.emit(Section::Functions, Op::Return);
  builder.emit(Section::Functions, Op::FunctionEnd);
  builder.emit(Section::ExecutionModes, Op::ExecutionMode, entry,
               ExecutionMode::LocalSize, 1u, 1u, 1u);
  builder.entry_point(ExecutionModel::GLCompute, entry, "main"_str);
  builder.emit(Section::MemoryModel, Op::MemoryModel, AddressingModel::Logical,
               MemoryModel::GLSL450);
  builder.emit(Section::Capabilities, Op::Capability, Capability::Shader);
  auto binary = builder.finish();
  ASSERT_TRUE(binary.is_ok());
  auto code = decode(binary.unwrap().as_slice());
  EXPECT_EQ(code[usize(5)], (2u << 16) | uint32_t(Op::Capability));
  auto reflected = spirvto::reflect(code.as_slice());
  ASSERT_TRUE(reflected.is_ok());
  EXPECT_EQ(reflected.unwrap().entry_point.as_str(), "main"_str);
  EXPECT_EQ(reflected.unwrap().execution_model, ExecutionModel::GLCompute);
}

TEST(Builder, StringPaddingAndInterfaceSuffix) {
  for (auto name :
       array<ref<str>, 4>{""_str, "abc"_str, "abcd"_str, "abcde"_str}) {
    Builder builder;
    auto entry = builder.id();
    auto interface = builder.id();
    auto interfaces = array<spirvto::Id, 1>{interface};
    builder.entry_point(spirvto::spv::ExecutionModel::GLCompute, entry, name,
                        interfaces.as_slice());
    auto binary = builder.finish();
    ASSERT_TRUE(binary.is_ok());
    auto code = decode(binary.unwrap().as_slice());
    auto string_words = name.len() / usize(4) + usize(1);
    EXPECT_EQ(code.len(), usize(9) + string_words);
    EXPECT_EQ(code[code.len() - usize(1)], interface.value);
    for (usize i{}; i < string_words * usize(4); ++i) {
      auto byte = uint8_t(code[usize(8) + i / usize(4)] >>
                          (8 * (i % usize(4)).to_primitive()));
      EXPECT_EQ(byte, i < name.len() ? name.as_bytes()[i].to_primitive()
                                     : uint8_t(0));
    }
  }
}

TEST(Builder, RejectsInvalidEncodingAndRetainsFirstError) {
  Builder invalid_version({.version = 0x00010700});
  EXPECT_EQ(invalid_version.finish().unwrap_err().kind,
            BuildErrorKind::InvalidVersion);
  Builder invalid_section;
  invalid_section.emit(Section::Count, Op::Nop);
  EXPECT_EQ(invalid_section.finish().unwrap_err().kind,
            BuildErrorKind::InvalidSection);
  Builder unknown;
  unknown.emit(Section::Functions, Op(0xffff));
  unknown.constant({}, 256, 8);
  EXPECT_EQ(unknown.finish().unwrap_err().kind,
            BuildErrorKind::UnknownInstruction);
  EXPECT_EQ(unknown.id().value, 0u);
  Builder invalid_constant;
  invalid_constant.constant({}, 256, 8);
  EXPECT_EQ(invalid_constant.finish().unwrap_err().kind,
            BuildErrorKind::InvalidConstant);
  Builder invalid_string;
  invalid_string.entry_point(spirvto::spv::ExecutionModel::GLCompute,
                             invalid_string.id(), "a\0b"_str);
  EXPECT_EQ(invalid_string.finish().unwrap_err().kind,
            BuildErrorKind::InvalidString);
  Builder invalid_result;
  invalid_result.emit(Section::Functions, Op::Label, 1u);
  EXPECT_EQ(invalid_result.finish().unwrap_err().kind,
            BuildErrorKind::InvalidResult);
  Builder missing_result;
  missing_result.emit(Section::Declarations, Op::TypeInt);
  EXPECT_EQ(missing_result.finish().unwrap_err().kind,
            BuildErrorKind::InvalidResult);
  Builder no_result;
  no_result.declare(Op::Store, {});
  EXPECT_EQ(no_result.finish().unwrap_err().kind,
            BuildErrorKind::InvalidResult);
  Builder too_long;
  Vec<uint32_t> operands;
  for (uint32_t i = 0; i < 65535; ++i)
    operands.push(uint32_t(0));
  too_long.instruction(Section::Debug, Op::Nop, operands.as_slice());
  EXPECT_EQ(too_long.finish().unwrap_err().kind,
            BuildErrorKind::InstructionTooLong);
}

TEST(Builder, OrdersDebugSubsectionsIndependentlyOfEmissionOrder) {
  Builder builder;
  auto type = builder.integer(32);
  builder.string_instruction(Section::Debug, Op::ModuleProcessed, {},
                             "test"_str);
  builder.string_instruction(Section::Debug, Op::Name, spirvto::words(type),
                             "integer"_str);
  auto source = builder.id();
  builder.string_instruction(Section::Debug, Op::String, spirvto::words(source),
                             "source"_str);
  builder.emit(Section::Debug, Op::Source,
               spirvto::spv::SourceLanguage::Unknown, 0u, source);
  auto module = builder.finish_module().unwrap();
  auto order = module.ordered_instructions();
  ASSERT_EQ(order.len(), usize(5));
  EXPECT_EQ(module.instruction(order[usize(0)])->op, Op::String);
  EXPECT_EQ(module.instruction(order[usize(1)])->op, Op::Source);
  EXPECT_EQ(module.instruction(order[usize(2)])->op, Op::Name);
  EXPECT_EQ(module.instruction(order[usize(3)])->op, Op::ModuleProcessed);
  EXPECT_EQ(module.instruction(order[usize(4)])->op, Op::TypeInt);
}
