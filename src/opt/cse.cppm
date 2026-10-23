module spirvto:opt.cse;

import rstd;
import :module;

using namespace rstd::prelude;

namespace spirvto {
// Typed result operations admitted by can_common have their result at word 2.
struct ExpressionKey {
  Word result;
  slice<Word> words;

  auto hash() const -> uint64_t;
  auto equivalent(const Module &module, const ExpressionKey &other) const
      -> bool;
};

template <typename Canonical>
auto canonical_expression_words(const Instruction &instruction,
                                const Canonical &canonical) -> Vec<Word> {
  auto words = instruction.words.clone();
  for (auto position : instruction.id_operands)
    words[usize(position)] = canonical(words[usize(position)]);
  return words;
}
} // namespace spirvto
