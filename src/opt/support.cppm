module spirvto:opt.support;

import rstd;
import :module;

using namespace rstd::prelude;

namespace spirvto {
struct IntegerShape {
  Word width = 0;
  bool boolean = false;
};
struct IntegerValue {
  Word type = 0;
  IntegerShape shape;
  uint64_t bits = 0;
};
enum class FoldKind { Integer, Copy, Composite };
struct FoldResult {
  Word replacement = 0;
  FoldKind kind = FoldKind::Integer;
};

} // namespace spirvto
