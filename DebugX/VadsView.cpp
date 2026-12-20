#include "pch.h"
#include "VadsView.h"
#include "DebugManager.h"
#include "ClipboardHelper.h"
#include <format>
#include <optional>

#pragma comment(lib, "d2d1.lib")

using namespace DebugEngine;
using namespace DebugX::Analysis;
using namespace NodeGraphCtrl;

namespace {
	// in graph units
	constexpr float NodeWidth = 230, NodeHeight = 82;
	constexpr float NodeGap = 16;			// between nodes of the same level
	constexpr float LevelGap = 50;
	constexpr float ReadableZoom = 0.45f;	// the least at which all of the tree is shown
	constexpr float RootZoom = 0.8f;

	std::wstring SizeText(ULONG64 size) {
		if (size >= 1ull << 40)
			return std::format(L"{:.4g} TB", size / double(1ull << 40));
		if (size >= 1 << 30)
			return std::format(L"{:.4g} GB", size / double(1 << 30));
		if (size >= 1 << 20)
			return std::format(L"{:.4g} MB", size / double(1 << 20));
		return std::format(L"{} KB", size >> 10);
	}

	std::wstring RangeText(const KernelVad& vad) {
		return std::format(L"{:X} - {:X}", vad.Start, vad.End);
	}

	// (dark enough for white text, in both themes)
	COLORREF FillColor(const KernelVad& vad) {
		if (!vad.HasFlags)
			return RGB(95, 95, 95);
		if (vad.Type == VadType::ImageMap)
			return RGB(46, 110, 64);
		if (vad.Type != VadType::None && vad.Type != VadType::WriteWatch)
			return RGB(135, 55, 60);
		if (vad.Private)
			return RGB(44, 92, 150);
		return vad.FileObject ? RGB(150, 88, 24) : RGB(105, 70, 145);
	}

	COLORREF Darker(COLORREF color) {
		return RGB(GetRValue(color) * 7 / 10, GetGValue(color) * 7 / 10, GetBValue(color) * 7 / 10);
	}

	// hex digits, with or without 0x and `
	std::optional<ULONG64> ParseAddress(std::wstring text) {
		std::erase(text, L'`');
		if (text.starts_with(L"0x") || text.starts_with(L"0X"))
			text.erase(0, 2);
		if (text.empty() || text.size() > 16 || text.find_first_not_of(L"0123456789abcdefABCDEF") != std::wstring::npos)
			return {};
		return wcstoull(text.c_str(), nullptr, 16);
	}

	bool SameTree(const VadTree& t1, const VadTree& t2) {
		return t1.Root == t2.Root && std::equal(t1.Vads.begin(), t1.Vads.end(), t2.Vads.begin(), t2.Vads.end(), [](auto& v1, auto& v2) {
			return v1.Address == v2.Address && v1.Start == v2.Start && v1.End == v2.End && v1.Left == v2.Left && v1.Right == v2.Right
				&& v1.Commit == v2.Commit && v1.Protection == v2.Protection && v1.Type == v2.Type && v1.FileObject == v2.FileObject;
			});
	}
}

LRESULT CVadsView::OnCreate(UINT, WPARAM, LPARAM, BOOL&) {
	m_Find.Create(*this, nullptr, nullptr, WS_CHILD | WS_VISIBLE | WS_BORDER | WS_TABSTOP | ES_AUTOHSCROLL, 0, FindId);
	m_Find.SetFont(AppFonts::UiFont());
	m_Find.SetCueBannerText(L"Find an address or text", TRUE);
	m_Status.Create(*this, nullptr, nullptr, WS_CHILD | WS_VISIBLE | SS_LEFTNOWORDWRAP | SS_CENTERIMAGE | SS_ENDELLIPSIS | SS_NOPREFIX);
	m_Status.SetFont(AppFonts::UiFont());

	m_Graph.Create(*this, 0, 0, 0, 0, WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS | WS_TABSTOP, NGCS_READONLY);
	m_Graph.SetDlgCtrlID(GraphId);
	m_Graph.OnArrow = [this](UINT key) { OnGraphArrow(key); };
	m_Graph.SetMinimapVisible(true);
	ApplyColors();
	UpdateStatus();

	InitPane();
	return 0;
}

LRESULT CVadsView::OnDestroy(UINT, WPARAM, LPARAM, BOOL& handled) {
	ExitPane();
	handled = FALSE;
	return 0;
}

LRESULT CVadsView::OnSize(UINT, WPARAM, LPARAM, BOOL&) {
	LayoutControls();
	return 0;
}

void CVadsView::LayoutControls() {
	CRect rc;
	GetClientRect(&rc);
	if (rc.IsRectEmpty())
		return;
	const int dpi = ::GetDpiForWindow(m_hWnd);
	auto scale = [&](int n) { return ::MulDiv(n, dpi, 96); };
	// (as big as the UI font needs)
	const int bar = AppFonts::TextHeight(AppFonts::UiFont()) + scale(10), margin = scale(4);
	const int find = std::min(scale(220), rc.Width() / 2);
	m_Find.MoveWindow(margin, margin / 2, find, bar - margin);
	m_Status.MoveWindow(find + margin * 3, 0, std::max(0, rc.Width() - find - margin * 4), bar);
	m_Graph.MoveWindow(0, bar, rc.Width(), std::max(0, rc.Height() - bar));
}

LRESULT CVadsView::OnSetFocus(UINT, WPARAM, LPARAM, BOOL&) {
	m_Graph.SetFocus();
	return 0;
}

LRESULT CVadsView::OnFontsChanged(UINT, WPARAM, LPARAM, BOOL&) {
	m_Find.SetFont(AppFonts::UiFont());
	m_Status.SetFont(AppFonts::UiFont());
	LayoutControls();
	return 0;
}

LRESULT CVadsView::OnThemeChanged(UINT, WPARAM, LPARAM, BOOL& handled) {
	ApplyColors();
	handled = FALSE;
	return 0;
}

void CVadsView::ApplyColors() {
	m_Graph.SetBackgroundColor(::GetSysColor(COLOR_WINDOW));
}

LRESULT CVadsView::OnShowVads(UINT, WPARAM, LPARAM lParam, BOOL&) {
	m_Asked = *reinterpret_cast<const ULONG64*>(lParam);
	m_AskedAt = 0;
	// (all of it, also when it is the process shown already)
	SetRoot(m_Data.Tree.Root);
	RequestRefresh();
	return 0;
}

void CVadsView::OnTargetEnded() {
	m_Data = {};
	m_Asked = m_AskedAt = m_RootVad = 0;
	BuildGraph();
	UpdateStatus();
	MarkDirty();
}

std::wstring CVadsView::SaveState() const {
	return std::format(L"h={};m={}", m_LeftToRight ? 1 : 0, m_Graph.IsMinimapVisible() ? 1 : 0);
}

void CVadsView::LoadState(PCWSTR state) {
	std::wstring_view text(state ? state : L"");
	if (text.find(L"m=0") != std::wstring_view::npos)
		m_Graph.SetMinimapVisible(false);
	if (bool leftToRight = text.find(L"h=1") != std::wstring_view::npos; leftToRight != m_LeftToRight) {
		m_LeftToRight = leftToRight;
		BuildGraph();
		ShowRoot();
	}
}

bool CVadsView::CanRefresh() const {
	auto& session = DebugManager::Session();
	// (a local kernel never stops: it can always be looked at)
	return session.HasTarget() && (session.Target() & TargetType::Kernel) == TargetType::Kernel && !session.IsRunning();
}

Task<void> CVadsView::Refresh() {
	auto alive = m_Lifetime.Watch();

	// (shared with the debug thread, which can outlive the window)
	auto data = std::make_shared<Snapshot>();
	const auto asked = m_Asked;
	co_await DebugManager::RunAsync([data, asked, askedAt = m_AskedAt, pinned = m_Pinned](IDebugClient* client) -> HRESULT {
		CComQIPtr<IDebugSystemObjects2> system(client);
		if (system)
			system->GetImplicitProcessDataOffset(&data->Implicit);
		// (the one asked for, until the debugger looks at another than it did then)
		data->Process = pinned || (asked && (askedAt == 0 || askedAt == data->Implicit)) ? asked : data->Implicit;
		if (!data->Process)
			return E_FAIL;
		KernelVadAnalyzer vads(client);
		data->Tree = vads.GetTree(data->Process);
		if (data->Tree.Valid) {
			KernelProcessAnalyzer process(client);
			process.SetProcess(data->Process);
			data->ProcessId = process.GetProcessId();
			data->Name = process.GetImageName();
		}
		return S_OK;
		});
	if (!*alive)
		co_return;

	// (another one can have been asked for meanwhile: then it is refreshed again)
	if (m_Asked == asked && !m_Pinned) {
		if (data->Process == asked)
			m_AskedAt = data->Implicit;
		else
			m_Asked = m_AskedAt = 0;
	}

	const bool sameProcess = data->Process == m_Data.Process && !m_Data.Tree.Vads.empty();
	if (!sameProcess || !SameTree(data->Tree, m_Data.Tree)) {
		// the same process: what was selected, and looked at, still is, as is the root chosen (unless that one is gone)
		auto selected = VadOf(m_Graph.GetSelectedNode());
		const auto address = sameProcess && selected >= 0 ? m_Data.Tree.Vads[selected].Address : 0;
		CRect rc;
		m_Graph.GetClientRect(&rc);
		const auto center = m_Graph.ClientToGraph(rc.CenterPoint());

		m_Data = std::move(*data);
		// (a pane made for a VAD has had no process yet the first time)
		if (!sameProcess && !m_Pinned)
			m_RootVad = 0;
		const auto root = m_RootVad;
		BuildGraph();
		if (sameProcess && m_RootVad == root) {
			m_Graph.CenterOn(center.X, center.Y);
			if (auto index = IndexOf(address); m_Shown.Contains(index))
				m_Graph.SelectNode(m_Nodes[index]);
		}
		else
			ShowRoot();
	}
	else
		m_Data = std::move(*data);
	UpdateStatus();
	RefreshDone();
}

void CVadsView::UpdateStatus() {
	auto& tree = m_Data.Tree;
	std::wstring text;
	if (!m_Data.Process)
		text = L"";
	else if (!tree.Valid)
		text = L"No VADs: the kernel's symbols are not loaded (_EPROCESS.VadRoot, _MMVAD_SHORT), or it is a 32-bit kernel.";
	else {
		text = std::format(L"{} ({}): ", (PCWSTR)m_Data.Name, m_Data.ProcessId);
		if (tree.Vads.empty())
			text += tree.Complete ? L"no VADs (an exited process, or one without user-mode memory)" : L"the VADs could not be read";
		else {
			ULONG64 commit = 0;
			for (int i = m_Shown.First; i <= m_Shown.Last; i++)
				commit += tree.Vads[i].Commit;
			if (m_RootVad)
				text += std::format(L"under {}: {} of ", RangeText(tree.Vads[m_Root]), m_Shown.Count());
			text += std::format(L"{} VADs, {} level{}, {} committed", tree.Vads.size(), tree.Height(m_Shown), tree.Height(m_Shown) == 1 ? L"" : L"s", SizeText(commit << 12));
			if (!tree.Complete)
				text += L" (not all: some could not be read)";
		}
	}
	m_Status.SetWindowText(text.c_str());

	// (a pane of its own is named after what it shows)
	if (m_Pinned && !tree.Vads.empty())
		SetPaneTitle(m_hWnd, (m_RootVad ? std::format(L"VAD {:X} ({})", tree.Vads[m_Root].Start, (PCWSTR)m_Data.Name)
			: std::format(L"VADs ({})", (PCWSTR)m_Data.Name)).c_str());
}

std::wstring CVadsView::VadText(const KernelVad& vad) const {
	auto text = std::format(L"{}\n{}, {}", RangeText(vad), (PCWSTR)VadKindName(vad), SizeText(vad.Size()));
	if (vad.HasFlags)
		text += std::format(L"\n{}", (PCWSTR)VadProtectionName(vad.Protection));
	text += std::format(L"\nCommit: {} pages\nVAD: 0x{:X}", vad.Commit, vad.Address);
	if (!vad.FileName.IsEmpty())
		text += std::format(L"\n{}", (PCWSTR)vad.FileName);
	return text;
}

void CVadsView::BuildGraph() {
	auto& vads = m_Data.Tree.Vads;
	auto model = std::make_unique<NodeGraphModel>();
	m_Nodes.assign(vads.size(), InvalidNode);
	m_VadOfNode.clear();
	m_Root = m_RootVad ? IndexOf(m_RootVad) : -1;
	if (m_Root < 0) {
		// (without a tree -- not read yet -- the root asked for still is)
		if (!vads.empty())
			m_RootVad = 0;
		m_Root = m_Data.Tree.Root;
	}
	m_Shown = m_Data.Tree.Subtree(m_Root);

	// Placed by address one way and by level the other. Between two nodes of the same level there is always one of a level
	// above (the one their branches part at), so that half of a node's room for each is enough for them not to overlap.
	const float step = ((m_LeftToRight ? NodeHeight : NodeWidth) + NodeGap) / 2;
	const float level = (m_LeftToRight ? NodeWidth : NodeHeight) + LevelGap;
	for (int i = m_Shown.First; i <= m_Shown.Last; i++) {
		auto& vad = vads[i];
		std::wstring label = std::format(L"{}, {}", (PCWSTR)VadKindName(vad), SizeText(vad.Size()));
		// (the file's name, or the protection; both are in the tooltip)
		if (vad.HasFlags)
			label += std::format(L"\n{}", (PCWSTR)VadProtectionName(vad.Protection));
		if (!vad.FileName.IsEmpty()) {
			// (on one line)
			constexpr int MaxName = 32;
			auto name = vad.FileName.Mid(vad.FileName.ReverseFind(L'\\') + 1);
			if (name.GetLength() > MaxName)
				name = name.Left(MaxName - 3) + L"...";
			label += std::format(L"\n{}", (PCWSTR)name);
		}

		const float along = (i - m_Shown.First) * step, across = (vad.Depth - vads[m_Root].Depth) * level;
		auto id = model->AddNode(std::move(label), m_LeftToRight ? across : along, m_LeftToRight ? along : across, NodeWidth, NodeHeight);
		auto node = model->GetNode(id);
		node->Style.FillColor = FillColor(vad);
		node->Style.BorderColor = Darker(node->Style.FillColor);
		node->Style.CornerRadius = 4;
		node->Content.Title = RangeText(vad);
		node->Tooltip = VadText(vad);
		m_Nodes[i] = id;
		m_VadOfNode[id] = i;
	}
	EdgeStyle style;
	style.Color = RGB(128, 128, 128);
	style.Directed = false;
	for (int i = m_Shown.First; i <= m_Shown.Last; i++) {
		for (auto child : { vads[i].Left, vads[i].Right }) {
			if (child >= 0)
				model->GetEdge(model->AddEdge(m_Nodes[i], m_Nodes[child]))->Style = style;
		}
	}
	// (the control owns it)
	m_Graph.SetModel(model.release());
}

void CVadsView::SetRoot(int index) {
	if (index < 0 || index >= static_cast<int>(m_Nodes.size()) || index == m_Root)
		return;
	const auto selected = VadOf(m_Graph.GetSelectedNode());
	m_RootVad = index == m_Data.Tree.Root ? 0 : m_Data.Tree.Vads[index].Address;
	BuildGraph();
	ShowRoot();
	UpdateStatus();
	// (going up, where it was among the rest)
	if (m_Shown.Contains(selected)) {
		m_Graph.SelectNode(m_Nodes[selected]);
		m_Graph.EnsureVisible(m_Nodes[selected]);
	}
}

void CVadsView::ShowRoot() {
	CRect rc;
	m_Graph.GetClientRect(&rc);
	if (m_Root < 0 || rc.IsRectEmpty())
		return;
	const float scale = ::GetDpiForWindow(m_Graph) / 96.0f;
	const auto bounds = m_Graph.GetModel()->GetBounds();
	if (std::min(rc.Width() / scale / bounds.Width(), rc.Height() / scale / bounds.Height()) >= ReadableZoom) {
		m_Graph.FitInView();
		// (a few nodes: not blown up)
		if (m_Graph.GetZoom() > 1)
			m_Graph.CenterOn((bounds.Left + bounds.Right) / 2, (bounds.Top + bounds.Bottom) / 2, 1);
		return;
	}
	// the root at the edge the tree grows from
	auto root = m_Graph.GetModel()->GetNode(m_Nodes[m_Root]);
	auto x = root->X, y = root->Y;
	if (m_LeftToRight)
		x += rc.Width() / scale / RootZoom / 2 - NodeWidth / 2 - NodeGap;
	else
		y += rc.Height() / scale / RootZoom / 2 - NodeHeight / 2 - NodeGap;
	m_Graph.CenterOn(x, y, RootZoom);
}

int CVadsView::VadOf(NodeId node) const {
	auto it = m_VadOfNode.find(node);
	return it == m_VadOfNode.end() ? -1 : it->second;
}

int CVadsView::IndexOf(ULONG64 vad) const {
	auto& vads = m_Data.Tree.Vads;
	auto it = std::find_if(vads.begin(), vads.end(), [&](auto& v) { return v.Address == vad; });
	return it == vads.end() ? -1 : static_cast<int>(it - vads.begin());
}

void CVadsView::SelectVad(int index) {
	if (index < 0 || index >= static_cast<int>(m_Nodes.size()))
		return;
	// (found outside what is shown)
	if (!m_Shown.Contains(index))
		SetRoot(m_Data.Tree.Root);
	m_Graph.SelectNode(m_Nodes[index]);
	// (in the middle, and large enough to read)
	auto node = m_Graph.GetModel()->GetNode(m_Nodes[index]);
	m_Graph.CenterOn(node->X, node->Y, m_Graph.GetZoom() < ReadableZoom ? RootZoom : 0.0f);
}

int CVadsView::Neighbor(int index, Direction direction) const {
	if (index < 0 || index >= static_cast<int>(m_Data.Tree.Vads.size()))
		return m_Root;
	auto& vad = m_Data.Tree.Vads[index];
	switch (direction) {
		case Direction::Parent: return index == m_Root ? -1 : vad.Parent;
		case Direction::Left: return vad.Left;
		case Direction::Right: return vad.Right;
	}
	return vad.Left >= 0 ? vad.Left : vad.Right;
}

void CVadsView::OnGraphArrow(UINT key) {
	// (as the tree is drawn: the lower addresses are on the left, or at the top)
	Direction direction;
	switch (key) {
		case VK_UP: direction = m_LeftToRight ? Direction::Left : Direction::Parent; break;
		case VK_LEFT: direction = m_LeftToRight ? Direction::Parent : Direction::Left; break;
		case VK_DOWN: direction = m_LeftToRight ? Direction::Right : Direction::Child; break;
		default: direction = m_LeftToRight ? Direction::Child : Direction::Right; break;
	}
	SelectVad(Neighbor(VadOf(m_Graph.GetSelectedNode()), direction));
}

LRESULT CVadsView::OnFindChar(UINT, WPARAM wParam, LPARAM, BOOL& handled) {
	if (wParam == VK_RETURN)
		Find();
	else if (wParam == VK_ESCAPE)
		m_Graph.SetFocus();
	else
		handled = FALSE;
	return 0;
}

Task<void> CVadsView::Find() {
	auto alive = m_Lifetime.Watch();
	CString value;
	m_Find.GetWindowText(value);
	value.Trim();
	if (value.IsEmpty() || m_Nodes.empty())
		co_return;
	std::wstring text(value);

	// an address; else a text (the next node with it: Enter again goes on; else one that is not in the graph, when it has
	// a part of the tree); else an expression (a symbol, @rsp, ...)
	auto found = -1;
	if (auto address = ParseAddress(text))
		found = m_Data.Tree.Find(*address);
	if (found < 0 && m_Graph.FindNext(text))
		found = VadOf(m_Graph.GetSelectedNode());
	for (int i = 0; found < 0 && i < static_cast<int>(m_Nodes.size()); i++) {
		if (!m_Shown.Contains(i) && ::StrStrIW(VadText(m_Data.Tree.Vads[i]).c_str(), text.c_str()))
			found = i;
	}
	if (found < 0) {
		ULONG64 address = 0;
		auto hr = co_await DebugManager::Debugger().Evaluate(text.c_str(), address);
		if (!*alive)
			co_return;
		if (SUCCEEDED(hr))
			found = m_Data.Tree.Find(address);
	}
	if (found >= 0)
		SelectVad(found);
	else
		::MessageBeep(MB_ICONWARNING);
}

LRESULT CVadsView::OnEditFind(WORD, WORD, HWND, BOOL&) {
	m_Find.SetFocus();
	m_Find.SetSelAll();
	return 1;
}

LRESULT CVadsView::OnEditCopy(WORD, WORD, HWND, BOOL&) {
	if (::GetFocus() == m_Find.m_hWnd)
		m_Find.Copy();
	else if (auto index = VadOf(m_Graph.GetSelectedNode()); index >= 0)
		ClipboardHelper::CopyText(m_hWnd, VadText(m_Data.Tree.Vads[index]).c_str());
	return 0;
}

LRESULT CVadsView::OnEditToFind(WORD, WORD id, HWND, BOOL&) {
	if (::GetFocus() == m_Find.m_hWnd)
		m_Find.SendMessage(id == ID_EDIT_PASTE ? WM_PASTE : WM_CUT);
	return 0;
}

void CVadsView::ShowDetails(const KernelVad& vad) {
	// (private memory has the short structure only)
	DebugManager::Debugger().ExecuteCommand(std::format(L"dt nt!{} 0x{:X}", vad.HasFlags && !vad.Private ? L"_MMVAD" : L"_MMVAD_SHORT", vad.Address).c_str());
}

Task<void> CVadsView::ShowVadMemory(ULONG64 process, KernelVad vad) {
	auto alive = m_Lifetime.Watch();
	auto& dbg = DebugManager::Debugger();
	auto name = m_Data.Name;

	ULONG64 current = 0;
	auto hr = co_await dbg.GetKernelProcess(current);
	if (!*alive)
		co_return;
	if (SUCCEEDED(hr) && current != process) {
		auto text = std::format(L"This is the memory of {}, which is not the process the debugger looks at.\n\nSwitch to it?", (PCWSTR)name);
		if (AtlMessageBox(m_hWnd, text.c_str(), IDS_TITLE, MB_YESNO | MB_ICONQUESTION) != IDYES || !*alive)
			co_return;
		hr = co_await dbg.SetKernelProcess(process);
		if (!*alive)
			co_return;
	}
	if (FAILED(hr)) {
		AtlMessageBox(m_hWnd, std::format(L"Failed to switch to process 0x{:X} (0x{:08X})", process, static_cast<unsigned>(hr)).c_str(),
			IDS_TITLE, MB_ICONERROR);
		co_return;
	}

	// (shared with the debug thread, which can outlive the window)
	struct Found {
		ULONG64 Address{ 0 }, Searched{ 0 };
	};
	auto found = std::make_shared<Found>();
	co_await DebugManager::RunAsync([found, start = vad.Start, end = vad.End](IDebugClient* client) -> HRESULT {
		found->Address = KernelVadAnalyzer(client).FindReadable(start, end, found->Searched);
		return S_OK;
		});
	if (!*alive)
		co_return;
	if (!found->Address) {
		auto text = std::format(L"Nothing can be read in {}: it is not committed, or it is paged out.", RangeText(vad));
		if (found->Searched < vad.Size())
			text += std::format(L"\n\n(Only its first {} were looked at.)", SizeText(found->Searched));
		AtlMessageBox(m_hWnd, text.c_str(), IDS_TITLE, MB_ICONINFORMATION);
		co_return;
	}
	ShowMemory(m_hWnd, { found->Address, vad.End - found->Address + 1 });
}

LRESULT CVadsView::OnGraphDoubleClick(int, LPNMHDR hdr, BOOL&) {
	auto index = VadOf(reinterpret_cast<NODEGRAPHNOTIFY*>(hdr)->NodeId);
	if (index >= 0)
		ShowDetails(m_Data.Tree.Vads[index]);
	return 1;
}

LRESULT CVadsView::OnGraphContextMenu(int, LPNMHDR hdr, BOOL&) {
	auto info = reinterpret_cast<NODEGRAPHCONTEXTMENUNOTIFY*>(hdr);
	const auto index = VadOf(info->NodeId);
	auto flags = [&](bool enabled) { return enabled ? MF_STRING : MF_STRING | MF_GRAYED; };
	const bool valid = index >= 0, any = !m_Nodes.empty();
	// (a copy: the menu runs a message loop, and a refresh can come in it)
	const auto vad = valid ? m_Data.Tree.Vads[index] : KernelVad{};
	const auto process = m_Data.Process;
	// (so that it shows which node the menu is for)
	if (valid)
		m_Graph.SelectNode(info->NodeId);

	enum { CmdDetails = 1, CmdVad, CmdMemory, CmdNewRoot, CmdNewPane, CmdRootUp, CmdWholeTree, CmdCopyVad, CmdCopyStart, CmdCopyText, CmdParent, CmdLeft, CmdRight, CmdRoot, CmdFit, CmdLeftToRight, CmdMap };
	CMenu menu;
	menu.CreatePopupMenu();
	menu.AppendMenu(flags(valid), CmdDetails, vad.HasFlags && !vad.Private ? L"&Details (dt nt!_MMVAD)" : L"&Details (dt nt!_MMVAD_SHORT)");
	menu.AppendMenu(flags(valid), CmdVad, L"&Analyze (!vad)");
	// (what is committed can still be paged out: that shows when it is read)
	menu.AppendMenu(flags(valid && !vad.IsReserved()), CmdMemory, L"S&how Memory");
	menu.AppendMenu(MF_SEPARATOR);
	menu.AppendMenu(flags(valid), CmdCopyText, L"&Copy\tCtrl+C");
	menu.AppendMenu(flags(valid), CmdCopyStart, L"Copy &Start Address");
	menu.AppendMenu(flags(valid), CmdCopyVad, L"Copy &VAD Address");
	menu.AppendMenu(MF_SEPARATOR);
	menu.AppendMenu(flags(valid && index != m_Root), CmdNewRoot, L"Make This the &New Root");
	menu.AppendMenu(flags(valid), CmdNewPane, L"&Open as the Root of a New Pane");
	menu.AppendMenu(flags(any && m_RootVad != 0), CmdRootUp, L"Move the Root &Up One Level");
	menu.AppendMenu(flags(any && m_RootVad != 0), CmdWholeTree, L"Show the &Whole Tree");
	menu.AppendMenu(MF_SEPARATOR);
	auto has = [&](Direction direction) { return valid && Neighbor(index, direction) >= 0; };
	menu.AppendMenu(flags(has(Direction::Parent)), CmdParent, L"Go to &Parent");
	menu.AppendMenu(flags(has(Direction::Left)), CmdLeft, L"Go to L&eft Child (lower addresses)");
	menu.AppendMenu(flags(has(Direction::Right)), CmdRight, L"Go to Ri&ght Child (higher addresses)");
	menu.AppendMenu(flags(any), CmdRoot, L"Go to &Root");
	menu.AppendMenu(MF_SEPARATOR);
	menu.AppendMenu(flags(any), CmdFit, L"&Fit in View\tF");
	menu.AppendMenu(MF_STRING | (m_LeftToRight ? MF_CHECKED : 0), CmdLeftToRight, L"&Left to Right");
	menu.AppendMenu(MF_STRING | (m_Graph.IsMinimapVisible() ? MF_CHECKED : 0), CmdMap, L"&Map\tM");
	if (valid)
		menu.SetMenuDefaultItem(CmdDetails);

	// (by its address: its index can be another one by now)
	auto go = [&](Direction direction) {
		if (auto now = IndexOf(vad.Address); now >= 0)
			SelectVad(Neighbor(now, direction));
	};
	switch (menu.TrackPopupMenu(TPM_RETURNCMD | TPM_RIGHTBUTTON, info->ScreenPt.x, info->ScreenPt.y, m_hWnd)) {
		case CmdDetails: ShowDetails(vad); break;
		// (1: this one only, in detail)
		case CmdVad: DebugManager::Debugger().ExecuteCommand(std::format(L"!vad 0x{:X} 1", vad.Address).c_str()); break;
		case CmdMemory: ShowVadMemory(process, vad); break;
		case CmdCopyVad: ClipboardHelper::CopyText(m_hWnd, std::format(L"0x{:X}", vad.Address).c_str()); break;
		case CmdCopyStart: ClipboardHelper::CopyText(m_hWnd, std::format(L"0x{:X}", vad.Start).c_str()); break;
		case CmdCopyText: ClipboardHelper::CopyText(m_hWnd, VadText(vad).c_str()); break;
		case CmdNewRoot: SetRoot(IndexOf(vad.Address)); break;
		case CmdNewPane: OpenVads(m_hWnd, { process, vad.Address, SaveState().c_str() }); break;
		case CmdRootUp:
			if (m_RootVad && m_Root >= 0)
				SetRoot(m_Data.Tree.Vads[m_Root].Parent);
			break;
		case CmdWholeTree: SetRoot(m_Data.Tree.Root); break;
		case CmdParent: go(Direction::Parent); break;
		case CmdLeft: go(Direction::Left); break;
		case CmdRight: go(Direction::Right); break;
		case CmdRoot: SelectVad(m_Root); break;
		case CmdFit: m_Graph.FitInView(); break;
		case CmdLeftToRight:
			m_LeftToRight = !m_LeftToRight;
			BuildGraph();
			ShowRoot();
			break;
		case CmdMap: m_Graph.SetMinimapVisible(!m_Graph.IsMinimapVisible()); break;
	}
	return 1;
}
