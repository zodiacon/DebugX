#pragma once

// Messages between DebugX's own windows.

// to the main frame (or, from it, to the Watch pane): add the expression lParam points to (PCWSTR, valid during the
// call) to the Watch pane, which is shown
constexpr UINT WM_ADDWATCH = WM_APP + 1;

// sends WM_ADDWATCH to the main frame -- the root owner, also of a pane floating in a window of its own
inline void AddToWatch(HWND from, PCWSTR expression) {
	if (expression && *expression)
		::SendMessage(::GetAncestor(from, GA_ROOTOWNER), WM_ADDWATCH, 0, reinterpret_cast<LPARAM>(expression));
}

// to the main frame (or, from it, to the Disassembly pane): show the code at the address expression lParam points to
// (PCWSTR, valid during the call) in the Disassembly pane, which is shown -- as its address bar's Go to does
constexpr UINT WM_GOTODISASSEMBLY = WM_APP + 2;

inline void GoToDisassembly(HWND from, PCWSTR expression) {
	if (expression && *expression)
		::SendMessage(::GetAncestor(from, GA_ROOTOWNER), WM_GOTODISASSEMBLY, 0, reinterpret_cast<LPARAM>(expression));
}

// to the main frame (or, from it, to the VAD Tree pane): show the VADs of the kernel process (its _EPROCESS) lParam points
// to (const ULONG64*, valid during the call) in the VAD Tree pane, which is shown
constexpr UINT WM_SHOWVADS = WM_APP + 3;

inline void ShowVads(HWND from, ULONG64 process) {
	::SendMessage(::GetAncestor(from, GA_ROOTOWNER), WM_SHOWVADS, 0, reinterpret_cast<LPARAM>(&process));
}

// to the main frame, from a VAD Tree pane (wParam): open a pane of its own for the tree under a VAD (lParam: OpenVadsInfo,
// valid during the call), next to the one that asks
constexpr UINT WM_OPENVADS = WM_APP + 4;

struct OpenVadsInfo {
	ULONG64 Process;	// the _EPROCESS
	ULONG64 Vad;		// the address of the one that is the root there
	PCWSTR State;		// what the new pane's LoadState gets: it looks like the one that asks
};

inline void OpenVads(HWND from, const OpenVadsInfo& info) {
	::SendMessage(::GetAncestor(from, GA_ROOTOWNER), WM_OPENVADS, reinterpret_cast<WPARAM>(from), reinterpret_cast<LPARAM>(&info));
}

// to the main frame (or, from it, to a Memory pane): show a block of memory (lParam: MemoryBlock, valid during the call)
// in a Memory pane -- the first that is not showing yet, else the last one
constexpr UINT WM_SHOWMEMORY = WM_APP + 7;

struct MemoryBlock {
	ULONG64 Address;
	ULONG64 Size;		// (a large one is not read to its end)
};

inline void ShowMemory(HWND from, const MemoryBlock& block) {
	::SendMessage(::GetAncestor(from, GA_ROOTOWNER), WM_SHOWMEMORY, 0, reinterpret_cast<LPARAM>(&block));
}

// to the main frame, from a pane (wParam): its title is now lParam (PCWSTR, valid during the call)
constexpr UINT WM_SETPANETITLE = WM_APP + 5;

inline void SetPaneTitle(HWND pane, PCWSTR title) {
	::SendMessage(::GetAncestor(pane, GA_ROOTOWNER), WM_SETPANETITLE, reinterpret_cast<WPARAM>(pane), reinterpret_cast<LPARAM>(title));
}

// the main frame, to itself: close the panes WM_OPENVADS opened (their target has ended)
constexpr UINT WM_CLOSEVADPANES = WM_APP + 6;
