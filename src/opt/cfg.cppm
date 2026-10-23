export module spirvto:opt.cfg;

import rstd;
import :module;

using namespace rstd::prelude;

export namespace spirvto {
struct ControlFlowReport {
  Word branches = 0;
  Word blocks = 0;
  Word phis = 0;
  Word merged = 0;
  Word functions = 0;
  auto changed() const -> bool {
    return branches || blocks || phis || merged || functions;
  }
};
auto optimize_control_flow(Module &module) -> Result<ControlFlowReport, Error>;
} // namespace spirvto
