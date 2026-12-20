// A stand-in for the kernel: a program whose symbols have the few kernel types that the VAD analyzer (DebugX.Kernel's
// KernelVadAnalyzer) looks at, with trees of them in its memory -- so that it can be tested without a kernel to attach to.
// (Not called nt: in user mode the engine takes that for ntdll.) The flags are laid out as Windows 10's, with the commit charge in u1; with VAD_NEW_LAYOUT as a later
// Windows 11's, where the flags have moved and it is a field of its own.
#include <Windows.h>

struct _RTL_BALANCED_NODE {
	union {
		_RTL_BALANCED_NODE* Children[2];
		struct {
			_RTL_BALANCED_NODE* Left;
			_RTL_BALANCED_NODE* Right;
		};
	};
	ULONG64 ParentValue;
};

struct _RTL_AVL_TREE {
	_RTL_BALANCED_NODE* Root;
};

struct _FILE_OBJECT {
	ULONG64 Type;
	struct {
		USHORT Length, MaximumLength;
		PWSTR Buffer;
	} FileName;
};

struct _EX_FAST_REF {
	ULONG64 Value;
};

struct _CONTROL_AREA {
	ULONG64 Segment;
	_EX_FAST_REF FilePointer;
};

struct _SUBSECTION {
	_CONTROL_AREA* ControlArea;
};

struct _MMVAD_FLAGS {
#ifdef VAD_NEW_LAYOUT
	ULONG DeleteInProgress : 1, NoChange : 1, VadType : 3, Protection : 5, PreferredNode : 7, PageSize : 2, PrivateMemory : 1;
#else
	ULONG Lock : 1, LockContended : 1, DeleteInProgress : 1, NoChange : 1, VadType : 3, Protection : 5, PreferredNode : 7,
		PageSize : 2, PrivateMemory : 1;
#endif
};

struct _MMVAD_FLAGS1 {
	ULONG CommitCharge : 31, MemCommit : 1;
};

struct _MMVAD_SHORT {
	_RTL_BALANCED_NODE VadNode;
	ULONG StartingVpn, EndingVpn;
	UCHAR StartingVpnHigh, EndingVpnHigh, CommitChargeHigh, Spare;
	LONG ReferenceCount;
	ULONG64 PushLock;
	union {
		ULONG LongFlags;
		_MMVAD_FLAGS VadFlags;
	} u;
#ifdef VAD_NEW_LAYOUT
	ULONG CommitCharge;
#else
	union {
		ULONG LongFlags1;
		_MMVAD_FLAGS1 VadFlags1;
	} u1;
#endif
};

struct _MMVAD {
	_MMVAD_SHORT Core;
	_SUBSECTION* Subsection;
};

struct _EPROCESS {
	ULONG64 Pcb;
	_RTL_AVL_TREE VadRoot;
	ULONG64 VadCount;
};

// the types have to be in the symbols
_EPROCESS g_Process, g_Empty, g_Loop, g_Broken;

const int VadCount = 12;
_MMVAD g_Vads[VadCount], g_LoopVads[3], g_BrokenVads[2];

static WCHAR g_Path[] = L"\\Windows\\System32\\ntdll.dll";
static _FILE_OBJECT g_File;
static _CONTROL_AREA g_ImageArea, g_PagefileArea;
static _SUBSECTION g_Image{ &g_ImageArea }, g_Pagefile{ &g_PagefileArea };

const ULONG64 NoCharge = ~0ull;

static void Set(_MMVAD& vad, ULONG64 start, ULONG64 end, ULONG type, ULONG protection, bool isPrivate, ULONG64 commit, _SUBSECTION* subsection) {
	auto& core = vad.Core;
	core.StartingVpn = static_cast<ULONG>(start >> 12);
	core.StartingVpnHigh = static_cast<UCHAR>(start >> 44);
	core.EndingVpn = static_cast<ULONG>(end >> 12);
	core.EndingVpnHigh = static_cast<UCHAR>(end >> 44);
	core.u.VadFlags.VadType = type;
	core.u.VadFlags.Protection = protection;
	core.u.VadFlags.PrivateMemory = isPrivate;
#ifdef VAD_NEW_LAYOUT
	core.CommitCharge = static_cast<ULONG>(commit);
#else
	core.u1.VadFlags1.CommitCharge = static_cast<ULONG>(commit);
#endif
	vad.Subsection = subsection;
}

// a balanced tree of the ones from first to last, which are in the order of their addresses
static _RTL_BALANCED_NODE* Build(int first, int last) {
	if (first > last)
		return nullptr;
	auto middle = (first + last) / 2;
	auto& node = g_Vads[middle].Core.VadNode;
	node.Left = Build(first, middle - 1);
	node.Right = Build(middle + 1, last);
	return &node;
}

int main() {
	g_File.FileName.Buffer = g_Path;
	g_File.FileName.Length = sizeof(g_Path) - sizeof(WCHAR);
	g_File.FileName.MaximumLength = sizeof(g_Path);
	g_ImageArea.FilePointer.Value = reinterpret_cast<ULONG64>(&g_File) | 7;		// (a reference count in the low bits)

	// private ones at 0x10000, 0x20000, ...; then a guarded one, a section of the paging file, and an image high up
	for (int i = 0; i < VadCount - 3; i++)
		Set(g_Vads[i], 0x10000ull * (i + 1), 0x10000ull * (i + 1) + 0x3000 + 0x1000ull * i - 1, 0, 4, true, i, nullptr);
	Set(g_Vads[VadCount - 3], 0x7FFE0000, 0x7FFE0FFF, 0, 4 | 0x10, true, NoCharge, nullptr);
	Set(g_Vads[VadCount - 2], 0x1F000000000, 0x1F0000FFFFF, 0, 1, false, 0, &g_Pagefile);
	Set(g_Vads[VadCount - 1], 0x7FFC12340000, 0x7FFC1253FFFF, 2, 7, false, 18, &g_Image);
	g_Process.VadRoot.Root = Build(0, VadCount - 1);
	g_Process.VadCount = VadCount;

	// links that go round: 0 -> right 1 -> right 2 -> right 0
	for (int i = 0; i < 3; i++) {
		Set(g_LoopVads[i], 0x10000ull * (i + 1), 0x10000ull * (i + 1) + 0xFFF, 0, 4, true, 1, nullptr);
		g_LoopVads[i].Core.VadNode.Right = &g_LoopVads[(i + 1) % 3].Core.VadNode;
	}
	g_Loop.VadRoot.Root = &g_LoopVads[0].Core.VadNode;

	// a link that cannot be followed, on the left of the root; what is on its right is still there
	Set(g_BrokenVads[0], 0x20000, 0x20FFF, 0, 4, true, 1, nullptr);
	Set(g_BrokenVads[1], 0x30000, 0x30FFF, 0, 4, true, 1, nullptr);
	g_BrokenVads[0].Core.VadNode.Left = reinterpret_cast<_RTL_BALANCED_NODE*>(0x10ull);
	g_BrokenVads[0].Core.VadNode.Right = &g_BrokenVads[1].Core.VadNode;
	g_Broken.VadRoot.Root = &g_BrokenVads[0].Core.VadNode;

	__debugbreak();
	return 0;
}
