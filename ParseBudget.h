// The hard wall-clock budget of the parse / processing running on the
// current thread. A single pathological export must never wedge the
// (single) JNI thread that runs the core.

#ifndef NF_TX_CORE_PARSEBUDGET_H
#define NF_TX_CORE_PARSEBUDGET_H

namespace ParseBudget {

//! Arm the budget (milliseconds). 0 = no budget, negative = already
//! expired (used to test the abort path).
void setMs(long long ms);

bool exceeded();

//! Record that the parse running on the current thread was cut by the
//! hard budget. unprocessedRows: the input rows the parser never read,
//! or 0 when every row was parsed but the wallet build stopped.
void markCut(int unprocessedRows);

//! true when the last parse on the current thread was cut by the budget.
bool wasCut();

//! Input rows the budget prevented from reading in the last (cut) parse.
int unprocessedRows();

//! Releases the budget however the call ends (an early return or a
//! throw), so a later call never runs against this call's deadline. The
//! release keeps the cut flags readable.
struct Release {
    ~Release() { setMs(0); }
};

} // namespace ParseBudget

#endif // NF_TX_CORE_PARSEBUDGET_H
