#include "ParseBudget.h"

#include <algorithm>
#include <chrono>

namespace ParseBudget {

namespace {
thread_local long long t_budgetMs = 0;
thread_local std::chrono::steady_clock::time_point t_deadline{};
// Per-parse result state (see markCut): the cut sites set it, setMs with a
// non-zero budget resets it - a parse never inherits a previous parse's cut
// state, and the end-of-parse release call (0) keeps it readable until the
// caller has consumed it.
thread_local bool t_cut = false;
thread_local int t_unprocessedRows = 0;
} // namespace

void setMs(long long ms) {
    t_budgetMs = ms;
    t_deadline = std::chrono::steady_clock::now() +
                 std::chrono::milliseconds(std::max(0LL, ms));
    if (ms != 0) {
        // A positive budget (or the negative "already expired" test hook)
        // starts a fresh parse unit: the result state must describe THIS
        // parse, never a previous one. The release call (0) that ends a
        // parse keeps the flags readable until the caller has consumed
        // them.
        t_cut = false;
        t_unprocessedRows = 0;
    }
}

bool exceeded() {
    // A negative budget is over at once, whatever the clock's step.
    return t_budgetMs < 0 || (t_budgetMs != 0 && std::chrono::steady_clock::now() > t_deadline);
}

void markCut(int unprocessedRows) {
    t_cut = true;
    t_unprocessedRows = unprocessedRows;
}

bool wasCut() {
    return t_cut;
}

int unprocessedRows() {
    return t_unprocessedRows;
}

} // namespace ParseBudget
