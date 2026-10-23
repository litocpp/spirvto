module spirvto;
import :opt.cse;
import rstd;

using namespace rstd::prelude;

namespace spirvto {
auto ExpressionKey::hash() const -> uint64_t {
  uint64_t hash = 14695981039346656037ull;
  for (usize position{}; position < words.len(); ++position)
    if (position != usize(2))
      hash = (hash ^ words[position]) * 1099511628211ull;
  return hash;
}

auto ExpressionKey::equivalent(const Module &module,
                               const ExpressionKey &other) const -> bool {
  if (words.len() != other.words.len())
    return false;
  for (usize position{}; position < words.len(); ++position)
    if (position != usize(2) && words[position] != other.words[position])
      return false;
  return module.same_result_metadata(result, other.result);
}
} // namespace spirvto
