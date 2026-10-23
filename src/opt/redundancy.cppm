export module spirvto:opt.redundancy;

import rstd;
export import :module;
import :dominance;
import :opt.semantics;

using namespace rstd::prelude;

export namespace spirvto {
struct RedundancyReport {
  Word commoned = 0;
  Word local_commoned = 0;
  Word cross_block_commoned = 0;
};
auto eliminate_redundancy(Module &module) -> Result<RedundancyReport, Error>;
} // namespace spirvto
