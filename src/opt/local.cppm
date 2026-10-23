export module spirvto:opt.local;

import rstd;
export import :module;
import :opt.semantics;
import :opt.integer;
import :opt.composite;

using namespace rstd::prelude;

export namespace spirvto {
struct LocalOptimizationReport {
  Word instructions_before = 0;
  Word instructions_after = 0;
  Word folded = 0;
  Word commoned = 0;
  Word dead = 0;
  Word integer_folds = 0;
  Word copies_removed = 0;
  Word composites_simplified = 0;
};

auto optimize_local(Module &module) -> Result<LocalOptimizationReport, Error>;
} // namespace spirvto
