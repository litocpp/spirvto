module spirvto:opt.rewrite;

import rstd;
import :module;

using namespace rstd::prelude;

namespace spirvto {
struct RewriteReport {
  uint64_t bitcasts = 0, integers = 0, composites = 0;
  auto changed() const -> bool {
    return bitcasts != 0 || integers != 0 || composites != 0;
  }
};
auto rewrite_simple(Module &module) -> Result<RewriteReport, Error>;
} // namespace spirvto
