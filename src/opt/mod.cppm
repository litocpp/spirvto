export module spirvto:opt;

import rstd;
export import :opt.local;
export import :opt.cfg;
export import :opt.inlining;
export import :opt.redundancy;
export import :opt.phi;

using namespace rstd::prelude;

export namespace spirvto {
inline constexpr Word optimization_revision = 5;

struct OptimizationOptions {
  bool control_flow = true;
  bool inline_functions = true;
  bool global_cse = true;
  Word max_cleanup_rounds = 8;
  InlineOptions inlining;
};

struct OptimizationReport : LocalOptimizationReport {
  ControlFlowReport control_flow;
  InlineReport inlining;
  Word local_commoned = 0;
  Word cross_block_commoned = 0;
  Word bitcasts_simplified = 0;
  Word integers_rewritten = 0;
  Word composites_rewritten = 0;
  Word phis_simplified = 0;
  Word cleanup_rounds = 0;
  bool cleanup_limit_reached = false;
};

auto optimize(Module &module, OptimizationOptions options = {})
    -> Result<OptimizationReport, Error>;
} // namespace spirvto
