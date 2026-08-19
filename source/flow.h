#pragma once

// Finding the boot UI flow in memory. Read-only.
//
// The startup logos and the legal screen are not playback logic, they are a
// rage__fwuiFlowBlock: a UI state machine with states named stinger and
// legal_screen. The mods that skip them redirect one link -- the stinger's
// "to_legal" target -- from legal_screen back to the stinger itself, so the
// legal state is never entered.
//
// Doing that at runtime means finding the parsed flow first. This scans
// committed memory for the names it would carry and reports what it finds. It
// hooks nothing and writes nothing; after a day of crashed startups the first
// step is allowed to be a look.
namespace flow {

// Walks the process's committed regions, skipping guard and no-access pages,
// and logs every region containing any of the flow's names, with a snippet.
//
// Costs a few hundred milliseconds and runs on the worker thread.
void search();

}  // namespace flow
