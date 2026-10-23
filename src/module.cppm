export module spirvto:module;

import rstd;
export import :instructions;

using namespace rstd::prelude;

export namespace spirvto {
using Word = rstd::uint32_t;

constexpr auto integer_literal_word(uint64_t bits, Word width, bool sign)
    -> Word {
  Word value = Word(bits);
  if (sign && width > 0 && width < 32 && (value & (Word(1) << (width - 1))))
    value |= ~((Word(1) << width) - 1);
  return value;
}

enum class ErrorKind {
  InvalidHeader,
  TruncatedInstruction,
  UnknownInstruction,
  InvalidOperand,
  InvalidId,
  InvalidString,
  MissingEntryPoint,
  UnsupportedType,
  UnsupportedConstant,
  UnsupportedDecoration,
  MissingDecoration,
  RecursiveType,
  Overflow,
  InvalidRewrite,
  ReferencedId
};
struct Error {
  ErrorKind kind;
  Word word_offset;
};
struct Use {
  usize instruction;
  Word operand = 0;
  auto operator==(const Use &) const -> bool = default;
};
struct Instruction {
  Word offset = 0, count = 0, result = 0, type = 0, function = 0, block = 0;
  spv::Op op = spv::Op::Nop;
  // Words include the instruction header; operand positions index this array.
  Vec<Word> words;
  Vec<Word> id_operands;
  Vec<Word> ids;
  bool erased = false;
  auto value(Word position) const -> Word { return words[usize(position)]; }
};
struct IdReplacement {
  Word from = 0, to = 0;
};
enum class ExtendedInstructionSet {
  Unknown,
  Glsl450,
  OpenCL100,
  NonSemantic,
  NonSemanticAuxData
};
enum class ReferenceKind { Semantic, Name, ResultDecoration, Pinned };
struct ResultDecoration {
  usize instruction{};
  spv::Decoration kind;
  Vec<Word> operands;
};
struct ResultMetadata {
  Vec<Use> semantic_uses, pinned_uses;
  Vec<usize> names;
  Vec<ResultDecoration> decorations;
};
class InstructionRemap {
  rstd::collections::BTreeMap<u32, Word> ids_;
  friend class Module;

public:
  explicit InstructionRemap(slice<IdReplacement> replacements);
};
struct PhiIncoming {
  Word value = 0, parent = 0;
};
struct SwitchCase {
  uint64_t literal = 0;
  Word target = 0;
};
struct SwitchTargets {
  Word selector = 0, default_target = 0, width = 0;
  Vec<SwitchCase> cases;
};
struct InstructionData {
  spv::Op op = spv::Op::Nop;
  // Operands exclude the binary header and include result type and result ID.
  Vec<Word> operands;
  static auto branch(Word target) -> InstructionData;
  static auto phi(Word type, Word result, slice<PhiIncoming> incoming)
      -> InstructionData;
};
struct Function {
  Word id = 0;
  usize instruction{}, end{};
  Vec<usize> parameters, instructions, calls;
  Vec<Word> blocks;
};
struct BasicBlock {
  Word id = 0, function = 0, merge = 0, continue_target = 0;
  usize label{};
  Option<usize> terminator;
  Vec<usize> instructions;
  Vec<Word> predecessors, successors;
};
class ControlFlow {
  Vec<Function> functions_;
  Vec<BasicBlock> blocks_;
  rstd::collections::BTreeMap<u32, usize> function_indices_, block_indices_;
  friend class Module;

public:
  auto functions() const -> slice<Function> { return functions_.as_slice(); }
  auto blocks() const -> slice<BasicBlock> { return blocks_.as_slice(); }
  auto function(Word id) const -> const Function *;
  auto block(Word id) const -> const BasicBlock *;
};
class ModuleParser;
class ModuleEdit;
class Module {
  array<Word, 5> header_{};
  Vec<Instruction> instructions_;
  Vec<Vec<Use>> uses_;
  Vec<Vec<usize>> use_slots_;
  Vec<usize> annotation_uses_;
  Vec<usize> order_;
  Vec<usize> added_declarations_;
  rstd::collections::BTreeMap<u64, Vec<Word>> constants_;
  bool constants_indexed_ = false;
  uint64_t revision_ = 0;
  rstd::collections::BTreeMap<u32, ExtendedInstructionSet> extended_sets_;
  rstd::collections::BTreeMap<u32, usize> definitions_;
  friend class ModuleParser;
  friend class ModuleEdit;
  static auto rebuild(Module module, slice<IdReplacement> replacements)
      -> Result<Module, Error>;
  auto mutable_definition(Word id) -> Instruction *;
  void detach_use(usize handle, usize operand);
  void record_extended_set(Word id, ref<str> name);

public:
  static auto parse(slice<Word> code) -> Result<Module, Error>;
  static auto parse(Vec<Word> code) -> Result<Module, Error>;
  static auto from_bytes(slice<uint8_t> code) -> Result<Module, Error>;
  auto revision() const -> uint64_t { return revision_; }
  auto version() const -> Word { return header_[usize(1)]; }
  auto generator() const -> Word { return header_[usize(2)]; }
  auto bound() const -> Word { return header_[usize(3)]; }
  auto instructions() const -> slice<Instruction> {
    return instructions_.as_slice();
  }
  auto instruction(usize handle) const -> const Instruction *;
  auto definition_index(Word id) const -> Option<usize>;
  auto definition(Word id) const -> const Instruction *;
  auto uses(Word id) const -> slice<Use>;
  auto has_annotations(Word id) const -> bool;
  auto extended_instruction_set(Word id) const -> ExtendedInstructionSet;
  auto reference_kind(Use use) const -> ReferenceKind;
  auto result_metadata(Word id) const -> ResultMetadata;
  auto same_result_metadata(Word left, Word right) const -> bool;
  auto has_pinned_references(Word id) const -> bool;
  auto has_semantic_uses(Word id) const -> bool;
  // Callers prove value equivalence and definition availability.
  auto erase_result(usize handle) -> Result<bool, Error>;
  auto replace_result(usize handle, Word replacement) -> Result<bool, Error>;
  auto is_annotation(usize handle) const -> bool;
  auto has_extension(ref<str> name) const -> bool;
  auto replace_all_uses(Word from, Word to) -> Result<bool, Error>;
  auto erase(usize handle) -> Result<bool, Error>;
  auto constant(Word type, uint64_t bits, Word width) -> Result<Word, Error>;
  auto ordered_instructions() const -> Vec<usize>;
  auto clone_instruction(usize handle,
                         slice<IdReplacement> replacements = {}) const
      -> Result<InstructionData, Error>;
  auto clone_instruction(usize handle,
                         const InstructionRemap &replacements) const
      -> Result<InstructionData, Error>;
  auto phi_incoming(usize handle) const -> Result<Vec<PhiIncoming>, Error>;
  auto switch_targets(usize handle) const -> Result<SwitchTargets, Error>;
  // The snapshot owns its values; rebuild it after changing the module.
  auto control_flow() const -> Result<ControlFlow, Error>;
  auto edit() -> ModuleEdit;
  auto encode_words() const -> Vec<Word>;
  auto encode() const -> Vec<uint8_t>;
};
class ModuleEdit {
  enum class Kind { Replace, Erase, Insert, Move };
  struct Edit {
    Kind kind;
    usize handle{}, anchor{};
    InstructionData data;
  };
  Module *module_;
  uint64_t revision_;
  Word bound_;
  usize next_handle_;
  Vec<Edit> edits_;
  Vec<IdReplacement> replacements_;
  bool finished_ = false;
  explicit ModuleEdit(Module &module);
  friend class Module;
  auto valid_handle(usize handle) const -> bool;

public:
  ModuleEdit(const ModuleEdit &) = delete;
  auto operator=(const ModuleEdit &) -> ModuleEdit & = delete;
  ModuleEdit(ModuleEdit &&) = default;
  auto operator=(ModuleEdit &&) -> ModuleEdit & = default;
  auto next_id() -> Result<Word, Error>;
  auto replace(usize handle, InstructionData data) -> Result<bool, Error>;
  auto erase(usize handle) -> Result<bool, Error>;
  auto erase_result(usize handle) -> Result<bool, Error>;
  auto replace_result(usize handle, Word replacement) -> Result<bool, Error>;
  auto insert_before(usize anchor, InstructionData data)
      -> Result<usize, Error>;
  auto move_before(usize handle, usize anchor) -> Result<bool, Error>;
  // Replacements are simultaneous; the last mapping for each source wins.
  auto replace_all_uses(Word from, Word to) -> Result<bool, Error>;
  // Failure leaves the module unchanged; edits can only be committed once.
  auto commit() -> Result<bool, Error>;
};
} // namespace spirvto
