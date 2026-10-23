#include <rstd/test/gtest.hpp>
import rstd;
import spirvto;

using namespace rstd::prelude;
using namespace rstd::literals;
using namespace spirvto;
using namespace spirvto::spv;

struct MetadataModule {
  Builder builder;
  Id type, input, result, other;
  MetadataModule() {
    type = builder.declare(Op::TypeFloat, words(32u));
    auto signature = builder.declare(Op::TypeFunction, words(type, type));
    auto function = builder.id();
    input = builder.id();
    builder.emit(Section::Functions, Op::Function, type, function,
                 FunctionControl::None, signature);
    builder.emit(Section::Functions, Op::FunctionParameter, type, input);
    builder.emit(Section::Functions, Op::Label, builder.id());
    result = builder.result(Section::Functions, Op::FAdd, type, input, input);
    other = builder.result(Section::Functions, Op::FAdd, type, input, input);
  }
  void name(Id value) {
    builder.string_instruction(Section::Debug, Op::Name, words(value),
                               "value"_str);
  }
  auto finish(Id returned) -> Module {
    builder.emit(Section::Functions, Op::ReturnValue, returned);
    builder.emit(Section::Functions, Op::FunctionEnd);
    return builder.finish_module().unwrap();
  }
};

TEST(ModuleMetadata, ErasesKnownAttachmentsAndPreservesOtherNames) {
  MetadataModule source;
  source.name(source.result);
  source.name(source.other);
  source.builder.emit(Section::Annotations, Op::Decorate, source.result,
                      Decoration::NoContraction);
  auto module = source.finish(source.other);
  auto metadata = module.result_metadata(source.result.value);
  EXPECT_TRUE(metadata.semantic_uses.is_empty());
  EXPECT_TRUE(metadata.pinned_uses.is_empty());
  ASSERT_EQ(metadata.names.len(), usize(1));
  ASSERT_EQ(metadata.decorations.len(), usize(1));
  EXPECT_EQ(metadata.decorations[usize(0)].kind, Decoration::NoContraction);
  auto before_revision = module.revision();
  ASSERT_TRUE(
      module.erase_result(module.definition_index(source.result.value).unwrap())
          .is_ok());
  EXPECT_GT(module.revision(), before_revision);
  EXPECT_EQ(module.definition(source.result.value), nullptr);
  EXPECT_EQ(module.result_metadata(source.other.value).names.len(), usize(1));
  EXPECT_EQ(Module::parse(module.encode_words()).unwrap().encode_words(),
            module.encode_words());
}

TEST(ModuleMetadata, ReplacesEquivalentDecoratedValuesAtomically) {
  MetadataModule source;
  for (auto value : array<Id, 2>{source.result, source.other}) {
    source.name(value);
    source.builder.emit(Section::Annotations, Op::Decorate, value,
                        Decoration::NoContraction);
  }
  auto module = source.finish(source.result);
  EXPECT_TRUE(
      module.same_result_metadata(source.result.value, source.other.value));
  auto edit = module.edit();
  ASSERT_TRUE(
      edit.replace_result(module.definition_index(source.result.value).unwrap(),
                          source.other.value)
          .is_ok());
  ASSERT_TRUE(edit.commit().is_ok());
  EXPECT_EQ(module.definition(source.result.value), nullptr);
  EXPECT_EQ(module.result_metadata(source.other.value).names.len(), usize(1));
  EXPECT_EQ(module.result_metadata(source.other.value).decorations.len(),
            usize(1));
  EXPECT_EQ(Module::parse(module.encode_words()).unwrap().encode_words(),
            module.encode_words());
}

TEST(ModuleMetadata, UnknownGroupedAndAuxiliaryReferencesPinValues) {
  for (Word mode = 0; mode < 3; ++mode) {
    MetadataModule source;
    source.name(source.result);
    if (mode == 0)
      source.builder.emit(Section::Annotations, Op::Decorate, source.result,
                          Decoration::Alignment, 4u);
    else if (mode == 1) {
      auto group = source.builder.id();
      source.builder.emit(Section::Annotations, Op::DecorationGroup, group);
      source.builder.emit(Section::Annotations, Op::Decorate, group,
                          Decoration::NoContraction);
      source.builder.emit(Section::Annotations, Op::GroupDecorate, group,
                          source.result);
    } else {
      auto set = source.builder.id();
      source.builder.string_instruction(Section::Imports, Op::ExtInstImport,
                                        words(set), "NonSemantic.AuxData"_str);
      source.builder.result(Section::Functions, Op::ExtInst, source.type, set,
                            1u, source.result);
    }
    auto module = source.finish(source.other);
    const auto before = module.encode_words();
    EXPECT_FALSE(
        module.result_metadata(source.result.value).pinned_uses.is_empty());
    EXPECT_FALSE(
        module.same_result_metadata(source.result.value, source.other.value));
    EXPECT_TRUE(
        module
            .erase_result(module.definition_index(source.result.value).unwrap())
            .is_err());
    EXPECT_TRUE(module
                    .replace_result(
                        module.definition_index(source.result.value).unwrap(),
                        source.other.value)
                    .is_err());
    EXPECT_EQ(module.encode_words(), before);
  }
}

TEST(ModuleMetadata, ClassifiesExtendedInstructionSetsOnce) {
  for (auto set_name : array<ref<str>, 5>{
           "GLSL.std.450"_str, "OpenCL.std"_str, "NonSemantic.AuxData"_str,
           "NonSemantic.DebugPrintf"_str, "Vendor.unknown"_str}) {
    MetadataModule source;
    auto set = source.builder.id();
    source.builder.string_instruction(Section::Imports, Op::ExtInstImport,
                                      words(set), set_name);
    source.builder.result(Section::Functions, Op::ExtInst, source.type, set, 1u,
                          source.result);
    auto module = source.finish(source.other);
    auto metadata = module.result_metadata(source.result.value);
    bool ordinary =
        set_name == "GLSL.std.450"_str || set_name == "OpenCL.std"_str;
    EXPECT_EQ(metadata.semantic_uses.len(), ordinary ? usize(1) : usize(0));
    EXPECT_EQ(metadata.pinned_uses.len(), ordinary ? usize(0) : usize(1));
    EXPECT_EQ(module.has_annotations(source.result.value), !ordinary);
    if (ordinary) {
      ASSERT_TRUE(module
                      .replace_result(
                          module.definition_index(source.result.value).unwrap(),
                          source.other.value)
                      .is_ok());
      EXPECT_EQ(module.result_metadata(source.other.value).semantic_uses.len(),
                usize(2));
    }
  }
}

TEST(ModuleMetadata, FailedAndStaleResultEditsLeaveAttachmentsUnchanged) {
  MetadataModule source;
  source.name(source.result);
  source.builder.emit(Section::Annotations, Op::Decorate, source.result,
                      Decoration::NoContraction);
  auto module = source.finish(source.other);
  const auto handle = module.definition_index(source.result.value).unwrap();
  const auto before = module.encode_words();
  auto edit = module.edit();
  ASSERT_TRUE(edit.erase_result(handle).is_ok());
  auto invalid = edit.next_id().unwrap();
  ASSERT_TRUE(
      edit.replace(module.definition_index(source.other.value).unwrap(),
                   InstructionData{Op::FAdd, words(source.type, source.other,
                                                   invalid, invalid)})
          .is_ok());
  EXPECT_TRUE(edit.commit().is_err());
  EXPECT_EQ(module.encode_words(), before);
  auto stale = module.edit();
  ASSERT_TRUE(stale.erase_result(handle).is_ok());
  ASSERT_TRUE(module.erase_result(handle).is_ok());
  const auto after = module.encode_words();
  EXPECT_TRUE(stale.commit().is_err());
  EXPECT_EQ(module.encode_words(), after);
}

TEST(ModuleMetadata, DifferentFloatDecorationsCannotBeReplaced) {
  MetadataModule source;
  source.builder.emit(Section::Annotations, Op::Decorate, source.result,
                      Decoration::NoContraction);
  auto module = source.finish(source.result);
  const auto before = module.encode_words();
  EXPECT_FALSE(
      module.same_result_metadata(source.result.value, source.other.value));
  EXPECT_TRUE(
      module
          .replace_result(module.definition_index(source.result.value).unwrap(),
                          source.other.value)
          .is_err());
  EXPECT_EQ(module.encode_words(), before);
}

TEST(ModuleMetadata, LocalCleanupDeletesDeadFloatResultsWithoutRelaxingValues) {
  MetadataModule source;
  source.name(source.result);
  source.builder.emit(Section::Annotations, Op::Decorate, source.result,
                      Decoration::NoContraction);
  auto integer = source.builder.integer(32);
  auto narrow = source.builder.declare(Op::TypeFloat, words(16u));
  auto converted = source.builder.result(Section::Functions, Op::FConvert,
                                         narrow, source.result);
  auto bits = source.builder.result(Section::Functions, Op::Bitcast, integer,
                                    source.result);
  source.builder.emit(Section::Annotations, Op::Decorate, converted,
                      Decoration::FPRoundingMode, FPRoundingMode::RTZ);
  auto module = source.finish(source.other);
  auto result = optimize_local(module);
  ASSERT_TRUE(result.is_ok());
  EXPECT_EQ(module.definition(source.result.value), nullptr);
  EXPECT_EQ(module.definition(converted.value), nullptr);
  EXPECT_EQ(module.definition(bits.value), nullptr);
  EXPECT_NE(module.definition(source.other.value), nullptr);
  EXPECT_GE(result->dead, 3u);
}

TEST(ModuleMetadata, RejectsSelfDependentReplacementBeforeRemovingNames) {
  MetadataModule source;
  source.name(source.result);
  auto dependent = source.builder.result(Section::Functions, Op::FNegate,
                                         source.type, source.result);
  auto module = source.finish(dependent);
  const auto before = module.encode_words();
  const auto handle = module.definition_index(source.result.value).unwrap();
  EXPECT_TRUE(module.replace_result(handle, dependent.value).is_err());
  auto edit = module.edit();
  EXPECT_TRUE(edit.replace_result(handle, dependent.value).is_err());
  EXPECT_FALSE(edit.commit().unwrap());
  EXPECT_EQ(module.encode_words(), before);
}

TEST(ModuleMetadata, BatchReplacementRejectsAnErasedDestinationAtomically) {
  MetadataModule source;
  source.name(source.result);
  source.name(source.other);
  auto module = source.finish(source.result);
  const auto before = module.encode_words();
  auto edit = module.edit();
  ASSERT_TRUE(
      edit.replace_result(module.definition_index(source.result.value).unwrap(),
                          source.other.value)
          .is_ok());
  ASSERT_TRUE(
      edit.erase(module.definition_index(source.other.value).unwrap()).is_ok());
  EXPECT_TRUE(edit.commit().is_err());
  EXPECT_EQ(module.encode_words(), before);
}
