#pragma once

#include <functional>
#include <unordered_map>
#include <NodeGraphControl.h>
#include "DebugX.Kernel.h"
#include "AppMessages.h"
#include "Lifetime.h"
#include "PaneBase.h"
#include "resource.h"

// the graph control, with the arrow keys for going round the tree (the control's own move the selected nodes)
class CVadGraph : public NodeGraphCtrl::CNodeGraphControl {
public:
	BEGIN_MSG_MAP(CVadGraph)
		MESSAGE_HANDLER(WM_KEYDOWN, OnKeyDown)
		CHAIN_MSG_MAP(NodeGraphCtrl::CNodeGraphControl)
	END_MSG_MAP()

	std::function<void(UINT)> OnArrow;

private:
	LRESULT OnKeyDown(UINT, WPARAM wParam, LPARAM, BOOL& handled) {
		if (wParam >= VK_LEFT && wParam <= VK_DOWN && OnArrow)
			OnArrow(static_cast<UINT>(wParam));
		else
			handled = FALSE;
		return 0;
	}
};

// The virtual address descriptors of a kernel process, as the tree they are in (a graph, WTLHelper's NodeGraphControl):
// each node is a range of its address space, with what it is (colored by it), its size, protection and file. A node's left
// side has the lower addresses, its right side the higher ones, and the nodes are placed in that order.
// The process is the one the debugger looks at, or one asked for (Kernel Processes > Show VAD Tree: WM_SHOWVADS) until
// the debugger looks at another one.
// A pane can also be made for the tree under one VAD (a node's right-click menu: WM_OPENVADS): it stays with that process,
// and the main frame closes it when the target ends.
// The arrow keys go from a node to its parent and children. A node's right-click menu can make it the root of the graph, which
// then has only the tree under it, and go back up from there.
// The box at the top finds the VAD an address (or an expression) is in, or the next one with the text.
class CVadsView :
	public CFrameWindowImpl<CVadsView, CWindow, CControlWinTraits>,
	public CPaneBase<CVadsView> {
public:
	using BaseFrame = CFrameWindowImpl<CVadsView, CWindow, CControlWinTraits>;

	// a process (its _EPROCESS): the pane stays with it, with a VAD (its address) as the root; 0: the VAD Tree pane
	explicit CVadsView(ULONG64 process = 0, ULONG64 rootVad = 0) : m_Find(this, 1), m_RootVad(rootVad), m_Asked(process), m_Pinned(process != 0) {
	}

	enum { FindId = 200, GraphId };

	BEGIN_MSG_MAP(CVadsView)
		MESSAGE_HANDLER(WM_CREATE, OnCreate)
		MESSAGE_HANDLER(WM_DESTROY, OnDestroy)
		MESSAGE_HANDLER(WM_SIZE, OnSize)
		MESSAGE_HANDLER(WM_SETFOCUS, OnSetFocus)
		MESSAGE_HANDLER(WM_SHOWVADS, OnShowVads)
		MESSAGE_HANDLER(WTLHelper::ThemeChangedMessage, OnThemeChanged)
		MESSAGE_HANDLER(AppFonts::FontsChangedMessage, OnFontsChanged)
		COMMAND_ID_HANDLER(ID_EDIT_FIND, OnEditFind)
		COMMAND_ID_HANDLER(ID_EDIT_GOTO, OnEditFind)
		COMMAND_ID_HANDLER(ID_EDIT_COPY, OnEditCopy)
		COMMAND_ID_HANDLER(ID_EDIT_PASTE, OnEditToFind)
		COMMAND_ID_HANDLER(ID_EDIT_CUT, OnEditToFind)
		NOTIFY_HANDLER(GraphId, NGCN_CONTEXTMENU, OnGraphContextMenu)
		NOTIFY_HANDLER(GraphId, NGCN_NODEDBLCLICK, OnGraphDoubleClick)
		CHAIN_MSG_MAP(CPaneBase<CVadsView>)
		CHAIN_MSG_MAP(BaseFrame)
	ALT_MSG_MAP(1)
		MESSAGE_HANDLER(WM_CHAR, OnFindChar)
	END_MSG_MAP()

	HWND Create(HWND hParent) override {
		return BaseFrame::Create(hParent, rcDefault, nullptr, WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS | WS_CLIPCHILDREN);
	}
	void OnFinalMessage(HWND) override {
		delete this;
	}

	// ISessionObserver: another process looked at
	void OnContextChanged() override {
		RequestRefresh();
	}
	void OnTargetEnded() override;

	// IPane: the direction of the tree and whether the map of it is shown ("h=1;m=1")
	std::wstring SaveState() const override;
	void LoadState(PCWSTR state) override;

	// CPaneBase
	bool CanRefresh() const;
	DebugEngine::Task<void> Refresh();

private:
	// what the debug thread collects (it can outlive the window)
	struct Snapshot {
		ULONG64 Process{ 0 };
		ULONG64 Implicit{ 0 };		// the process the debugger looks at
		ULONG ProcessId{ 0 };
		CString Name;
		DebugX::Analysis::VadTree Tree;
	};

	LRESULT OnCreate(UINT, WPARAM, LPARAM, BOOL&);
	LRESULT OnDestroy(UINT, WPARAM, LPARAM, BOOL&);
	LRESULT OnSize(UINT, WPARAM, LPARAM, BOOL&);
	LRESULT OnSetFocus(UINT, WPARAM, LPARAM, BOOL&);
	LRESULT OnShowVads(UINT, WPARAM, LPARAM lParam, BOOL&);
	LRESULT OnThemeChanged(UINT, WPARAM, LPARAM, BOOL& handled);
	LRESULT OnFontsChanged(UINT, WPARAM, LPARAM, BOOL&);
	LRESULT OnEditFind(WORD, WORD, HWND, BOOL&);
	LRESULT OnEditCopy(WORD, WORD, HWND, BOOL&);
	LRESULT OnEditToFind(WORD, WORD id, HWND, BOOL&);
	LRESULT OnGraphContextMenu(int, LPNMHDR hdr, BOOL&);
	LRESULT OnGraphDoubleClick(int, LPNMHDR hdr, BOOL&);
	LRESULT OnFindChar(UINT, WPARAM wParam, LPARAM, BOOL& handled);

	void LayoutControls();
	void UpdateStatus();
	// the graph of m_Data's tree
	void BuildGraph();
	// makes a VAD the root of the graph (the tree's: all of it is shown)
	void SetRoot(int index);
	// all of the graph, if it can be read then; else its root, at a readable size
	void ShowRoot();
	void ApplyColors();
	// the text of the box (an address, a text, an expression): the VAD it finds is selected and shown
	DebugEngine::Task<void> Find();
	void SelectVad(int index);
	// the VAD next to one in the graph, -1 if there is none; of none: the root. Child: the left one, else the right one
	enum class Direction { Parent, Left, Right, Child };
	int Neighbor(int index, Direction direction) const;
	void OnGraphArrow(UINT key);
	// the index of a node's VAD, -1 for none
	int VadOf(NodeGraphCtrl::NodeId node) const;
	// the index of the VAD at an address (the structure's), -1 for none
	int IndexOf(ULONG64 vad) const;
	std::wstring VadText(const DebugX::Analysis::KernelVad& vad) const;
	void ShowDetails(const DebugX::Analysis::KernelVad& vad);
	// a VAD's memory in a Memory pane, from the first page that can be read. It is read in the process the debugger looks
	// at: when the VAD is another's, it asks whether to switch to that one.
	DebugEngine::Task<void> ShowVadMemory(ULONG64 process, DebugX::Analysis::KernelVad vad);

	CContainedWindowT<CEdit> m_Find;
	CStatic m_Status;
	CVadGraph m_Graph;
	Snapshot m_Data;
	std::vector<NodeGraphCtrl::NodeId> m_Nodes;		// of each VAD; InvalidNode: not in the graph
	std::unordered_map<NodeGraphCtrl::NodeId, int> m_VadOfNode;
	ULONG64 m_RootVad{ 0 };			// the VAD (its address) chosen as the graph's root; 0: the tree's own
	int m_Root{ -1 };				// the graph's root, and the VADs under it
	DebugX::Analysis::VadTree::Range m_Shown;
	ULONG64 m_Asked{ 0 };			// the process asked for; 0: the one the debugger looks at
	ULONG64 m_AskedAt{ 0 };			// ... while the debugger looked at this one (0: not known yet)
	const bool m_Pinned;			// always the process asked for
	bool m_LeftToRight{ false };
	Lifetime m_Lifetime;
};
