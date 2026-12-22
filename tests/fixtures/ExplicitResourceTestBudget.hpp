#ifndef TYE_TEST_EXPLICIT_RESOURCE_BUDGET_HPP
#define TYE_TEST_EXPLICIT_RESOURCE_BUDGET_HPP

#include <stdexcept>
#include <common/include/coreOnly/tye/common/BudgetLedger.hpp>

namespace tye::test {

// The standalone test caller supplies this ledger explicitly. ResourceManager
// never constructs a fallback; failure/limit tests supply their own fresh ledger.
inline BudgetLedger* ExplicitResourceBudget() {
    static auto ledger = BudgetLedger::Create(BudgetLedgerConfig::Defaults());
    if (!ledger) throw std::runtime_error("could not create the explicit test Resource ledger");
    return ledger.Value().get();
}

}  // namespace tye::test
#endif
