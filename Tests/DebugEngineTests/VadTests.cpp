// The VAD tree of a process (DebugX.Kernel's KernelVadAnalyzer), on a program that stands in for the kernel: vads.exe has the
// kernel's types and trees of VADs (Targets\vads\vads.cpp). The kernel suite looks at a real one, when there is a kernel.
#include "Harness.h"
#include <atlstr.h>
#include "DebugX.Kernel.h"

using namespace DebugEngine;
using namespace DebugX::Analysis;

Task<void> VadSuite(DebuggerX& dbg) {
	auto hr = co_await dbg.LaunchAndAttach(Target(L"vads").c_str());
	Check(SUCCEEDED(hr), "launch vads.exe");
	if (FAILED(hr)) {
		::PostQuitMessage(0);
		co_return;
	}
	// (to its breakpoint, where the trees are built)
	co_await dbg.Go();

	VadTree tree, empty, loop, broken;
	ULONG64 readable = 0, unreadable = 1, searched = 0, unused = 0;
	auto start = ::GetTickCount64();
	auto process = co_await Eval(dbg, L"vads!g_Process"), none = co_await Eval(dbg, L"vads!g_Empty");
	auto loops = co_await Eval(dbg, L"vads!g_Loop"), breaks = co_await Eval(dbg, L"vads!g_Broken"), vads = co_await Eval(dbg, L"vads!g_Vads");
	co_await dbg.RunAsync([&](IDebugClient* client) -> HRESULT {
		KernelVadAnalyzer analyzer(client, "vads");
		tree = analyzer.GetTree(process);
		empty = analyzer.GetTree(none);
		loop = analyzer.GetTree(loops);
		broken = analyzer.GetTree(breaks);
		// (the shared user data page; the first 64 KB, which are never there)
		readable = analyzer.FindReadable(0x7FFE0000, 0x7FFE0FFF, unused);
		unreadable = analyzer.FindReadable(0, 0xFFFF, searched);
		return S_OK;
		});
	for (auto& v : tree.Vads)
		printf("  %*s%llX-%llX %ls %ls commit %llu %ls\n", v.Depth * 2, "", v.Start, v.End, (PCWSTR)VadKindName(v),
			(PCWSTR)VadProtectionName(v.Protection), v.Commit, (PCWSTR)v.FileName);

	Check(tree.Valid && tree.Complete && tree.Vads.size() == 12 && tree.Count == 12, "all 12 VADs");
	if (tree.Vads.size() == 12) {
		auto& v = tree.Vads;
		Check(std::is_sorted(v.begin(), v.end(), [](auto& a, auto& b) { return a.Start < b.Start; }), "in the order of their addresses");
		Check(tree.Root == 5 && v[5].Parent == -1 && v[5].Depth == 0 && v[5].Left == 2 && v[5].Right == 8, "the root, and its children");
		bool links = true;
		for (int i = 0; i < 12; i++) {
			for (auto child : { v[i].Left, v[i].Right })
				links = links && (child < 0 || (v[child].Parent == i && v[child].Depth == v[i].Depth + 1));
			links = links && (v[i].Left < i) && (v[i].Right < 0 || v[i].Right > i) && (i == tree.Root || v[i].Parent >= 0);
		}
		Check(links && tree.Height() == 4, "every child has its parent, a level down");
		auto all = tree.Subtree(tree.Root), low = tree.Subtree(2), high = tree.Subtree(8), leaf = tree.Subtree(11), nothing = tree.Subtree(-1);
		Check(all.First == 0 && all.Last == 11 && low.First == 0 && low.Last == 4 && high.First == 6 && high.Last == 11, "the tree under a VAD");
		Check(tree.Height(all) == 4 && tree.Height(high) == 3 && leaf.Count() == 1 && tree.Height(leaf) == 1 && nothing.Count() == 0
			&& tree.Height(nothing) == 0 && low.Contains(4) && !low.Contains(5), "its levels, a leaf's and none's");
		Check(v[0].Address == vads, "a VAD's address");
		Check(v[3].Start == 0x40000 && v[3].End == 0x45FFF && v[3].Size() == 0x6000, "a range");
		Check(v[3].HasFlags && v[3].Private && v[3].Type == VadType::None && v[3].Commit == 3 && VadProtectionName(v[3].Protection) == L"READWRITE"
			&& VadKindName(v[3]) == L"Private", "private memory");
		Check(VadProtectionName(v[9].Protection) == L"READWRITE | GUARD", "a guard page");
		Check(v[9].Commit == 0 && !v[9].HasCommit && !v[9].IsReserved(), "a commit charge of all ones is none");
		auto reserved = v[3];
		reserved.Commit = 0;
		Check(v[3].HasCommit && !v[3].IsReserved() && reserved.IsReserved() && !v[10].IsReserved(), "what is only reserved");
		Check(!v[10].Private && v[10].ControlArea != 0 && v[10].FileObject == 0 && VadKindName(v[10]) == L"Pagefile Section", "a section of the paging file");
		Check(v[11].Start == 0x7FFC12340000 && v[11].Type == VadType::ImageMap && v[11].Commit == 18
			&& VadProtectionName(v[11].Protection) == L"EXECUTE_WRITECOPY", "an image, above 4 GB of pages");
		Check(v[11].FileName == L"\\Windows\\System32\\ntdll.dll", "its file");
		Check(tree.Find(0x45FFF) == 3 && tree.Find(0x46000) == -1 && tree.Find(0xFFF) == -1 && tree.Find(0x7FFC12345678) == 11, "the VAD of an address");
	}
	Check(readable == 0x7FFE0000 && unreadable == 0 && searched == 0x10000, "the first readable page of a range, or none");
	Check(empty.Valid && empty.Complete && empty.Vads.empty() && empty.Root == -1, "a process without VADs");
	Check(loop.Valid && !loop.Complete && loop.Vads.size() == 3, "links that go round end, with what was found");
	Check(broken.Valid && !broken.Complete && broken.Vads.size() == 2 && broken.Root == 0 && broken.Vads[0].Right == 1, "a link that cannot be read: the rest is there");
	Check(::GetTickCount64() - start < 20000, "in good time");

	co_await dbg.Stop();
	::PostQuitMessage(0);
}
