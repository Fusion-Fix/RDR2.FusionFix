#pragma once

// Measures the COM call behind the input lag.
//
// The Nexus fix for this bug names a cause our own measurement did not reach:
// `UpdateConnectionState` was changed to use `INetworkListManager::GetConnectivity`
// instead of `InternetGetConnectedState`, and does it badly enough to stall
// keyboard processing. That fills in the middle of the chain -- our log showed
// the global WH_KEYBOARD_LL and the system-wide wait, but not why the callback
// was slow.
//
// It matters because the two fixes differ: declining the hook removes whatever
// UpdateConnectionState does on that path, which may cost Red Dead Online its
// connectivity notifications. Making the COM call fast instead would keep both.
//
// So, before building that: is CLSID_NetworkListManager actually created, and
// is GetConnectivity actually slow and actually called per keystroke? This
// hooks CoCreateInstance, finds the interface, times slot 13 and counts it.
//
// Nothing here touches a game address.
namespace comprobe {

void init();

}  // namespace comprobe
