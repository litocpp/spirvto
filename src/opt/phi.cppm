export module spirvto:opt.phi;

import rstd;
export import :module;

using namespace rstd::prelude;

export namespace spirvto {
struct PhiReport {
  Word simplified = 0;
};
auto simplify_phis(Module &module) -> Result<PhiReport, Error>;
} // namespace spirvto
