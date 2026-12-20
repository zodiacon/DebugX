#include "pch.h"
#include "KernelVadAnalyzer.h"
#include <algorithm>
#include <unordered_set>

using namespace DebugX::Analysis;

namespace {
	constexpr ULONG PageShift = 12;
}

int VadTree::Find(ULONG64 address) const {
	auto it = std::upper_bound(Vads.begin(), Vads.end(), address, [](ULONG64 a, const KernelVad& v) { return a < v.Start; });
	if (it == Vads.begin())
		return -1;
	--it;
	return address <= it->End ? static_cast<int>(it - Vads.begin()) : -1;
}

int VadTree::Height() const {
	return Height(Range{ 0, static_cast<int>(Vads.size()) - 1 });
}

VadTree::Range VadTree::Subtree(int root) const {
	if (root < 0 || root >= static_cast<int>(Vads.size()))
		return {};
	// (in address order: from the last one on the left to the last one on the right)
	Range range{ root, root };
	while (Vads[range.First].Left >= 0)
		range.First = Vads[range.First].Left;
	while (Vads[range.Last].Right >= 0)
		range.Last = Vads[range.Last].Right;
	return range;
}

int VadTree::Height(const Range& range) const {
	if (range.Count() <= 0)
		return 0;
	// (the least depth is the range's root's)
	int least = Vads[range.First].Depth, most = least;
	for (int i = range.First; i <= range.Last; i++) {
		least = (std::min)(least, Vads[i].Depth);
		most = (std::max)(most, Vads[i].Depth);
	}
	return most - least + 1;
}

KernelVadAnalyzer::KernelVadAnalyzer(IDebugClient* client, PCSTR module) : KernelAnalyzerBase(client, module), m_Objects(client) {
}

VadTree KernelVadAnalyzer::GetTree(ULONG64 process) const {
	VadTree tree;
	CComQIPtr<IDebugControl> control(Client());
	if (!process || !control || control->IsPointer64Bit() != S_OK)
		return tree;

	auto processType = GetTypeId("_EPROCESS"), shortType = GetTypeId("_MMVAD_SHORT"), longType = GetTypeId("_MMVAD");
	auto nodeType = GetTypeId("_RTL_BALANCED_NODE");
	auto root = GetFieldOffset(processType, "VadRoot"), count = GetFieldOffset(processType, "VadCount");
	auto left = GetFieldOffset(nodeType, "Left"), right = GetFieldOffset(nodeType, "Right");
	auto node = GetFieldOffset(shortType, "VadNode");
	auto startVpn = GetFieldOffset(shortType, "StartingVpn"), endVpn = GetFieldOffset(shortType, "EndingVpn");
	auto startHigh = GetFieldOffset(shortType, "StartingVpnHigh"), endHigh = GetFieldOffset(shortType, "EndingVpnHigh");
	if (root < 0 || left < 0 || right < 0 || node < 0 || startVpn < 0 || endVpn < 0)
		return tree;

	// the flags, and the commit charge: a field of its own, or (before) bits of u1
	auto flags = GetFieldOffset(shortType, "u");
	auto type = GetBitField("_MMVAD_FLAGS", "VadType"), protection = GetBitField("_MMVAD_FLAGS", "Protection");
	auto isPrivate = GetBitField("_MMVAD_FLAGS", "PrivateMemory");
	const bool hasFlags = flags >= 0 && type && protection && isPrivate;
	auto commit = GetFieldOffset(shortType, "CommitCharge"), commitHigh = GetFieldOffset(shortType, "CommitChargeHigh");
	BitField commitBits{ 0, 0, 32 };
	if (commit < 0) {
		commit = GetFieldOffset(shortType, "u1");
		commitBits = GetBitField("_MMVAD_FLAGS1", "CommitCharge");
	}
	auto subsection = GetFieldOffset(longType, "Subsection");
	auto controlArea = GetFieldOffset(GetTypeId("_SUBSECTION"), "ControlArea");
	auto filePointer = GetFieldOffset(GetTypeId("_CONTROL_AREA"), "FilePointer");
	auto fileName = GetFieldOffset(GetTypeId("_FILE_OBJECT"), "FileName");

	ULONG size = 0;
	if (FAILED(Symbols()->GetTypeSize(KernelBase(), shortType, &size)) || size == 0 || size > 4096)
		return tree;

	HRESULT hr;
	auto top = ReadVirtual<ULONG64>(process + root, &hr);
	if (count >= 0)
		tree.Count = ReadVirtual<ULONG64>(process + count);
	tree.Valid = true;
	if (FAILED(hr)) {
		tree.Complete = false;
		return tree;
	}

	// (each VAD read in one go: a kernel over a connection is slow to ask)
	std::vector<BYTE> buffer(size);
	auto at = [&](int offset, auto value) {
		if (offset >= 0 && offset + sizeof(value) <= buffer.size())
			memcpy(&value, buffer.data() + offset, sizeof(value));
		else
			value = {};
		return value;
	};

	// in order, with a stack of its own (the links can be anything): what is on it has been read, and its left side is done
	// when it comes off
	struct Pending {
		KernelVad Vad;
		ULONG64 Right;
	};
	std::vector<Pending> stack;
	std::unordered_set<ULONG64> seen;
	auto next = top;
	int depth = 0;
	int leftIndex = -1;				// the root of the subtree just finished
	std::vector<int> rightOf;		// the nodes whose right side is being walked, and the stack's size then
	std::vector<size_t> rightLevel;

	while (true) {
		// down the left side
		while (next) {
			if (seen.size() >= MaxVads || !seen.insert(next).second) {
				tree.Complete = false;
				break;
			}
			ULONG read = 0;
			if (FAILED(Data()->ReadVirtual(next - node, buffer.data(), size, &read)) || read != size) {
				tree.Complete = false;
				break;
			}
			Pending p{};
			auto& vad = p.Vad;
			vad.Address = next - node;
			vad.Depth = depth++;
			vad.Start = (at(startVpn, ULONG{}) | static_cast<ULONG64>(at(startHigh, UCHAR{})) << 32) << PageShift;
			vad.End = ((at(endVpn, ULONG{}) | static_cast<ULONG64>(at(endHigh, UCHAR{})) << 32) << PageShift) | ((1 << PageShift) - 1);
			if (hasFlags) {
				vad.HasFlags = true;
				vad.Type = static_cast<VadType>(type.Get(at(flags + type.Offset, ULONG{})));
				vad.Protection = static_cast<ULONG>(protection.Get(at(flags + protection.Offset, ULONG{})));
				vad.Private = isPrivate.Get(at(flags + isPrivate.Offset, ULONG{})) != 0;
			}
			if (commit >= 0 && commitBits) {
				auto low = commitBits.Get(at(commit + commitBits.Offset, ULONG{}));
				// (all ones: no charge is kept for it)
				vad.HasCommit = low != commitBits.Get(~0ull);
				if (vad.HasCommit)
					vad.Commit = low | static_cast<ULONG64>(at(commitHigh, UCHAR{})) << commitBits.Width;
			}
			p.Right = at(node + right, ULONG64{});
			next = at(node + left, ULONG64{});
			stack.push_back(std::move(p));
			leftIndex = -1;
		}
		next = 0;

		// the right sides that are done: the subtree's root is what its parent gets
		while (!rightLevel.empty() && rightLevel.back() == stack.size()) {
			auto parent = rightOf.back();
			rightOf.pop_back();
			rightLevel.pop_back();
			tree.Vads[parent].Right = leftIndex;
			if (leftIndex >= 0)
				tree.Vads[leftIndex].Parent = parent;
			leftIndex = parent;
		}
		if (stack.empty())
			break;

		// its left side is done: its turn
		auto p = std::move(stack.back());
		stack.pop_back();
		const int index = static_cast<int>(tree.Vads.size());
		p.Vad.Left = leftIndex;
		if (leftIndex >= 0)
			tree.Vads[leftIndex].Parent = index;
		depth = p.Vad.Depth + 1;
		tree.Vads.push_back(std::move(p.Vad));
		rightOf.push_back(index);
		rightLevel.push_back(stack.size());
		next = p.Right;
		leftIndex = -1;
	}
	tree.Root = leftIndex;

	// what the sections map
	for (auto& vad : tree.Vads) {
		if (!vad.HasFlags || vad.Private || subsection < 0 || controlArea < 0)
			continue;
		if (auto address = ReadVirtual<ULONG64>(vad.Address + subsection))
			vad.ControlArea = ReadVirtual<ULONG64>(address + controlArea);
		if (vad.ControlArea && filePointer >= 0)
			vad.FileObject = ReadVirtual<ULONG64>(vad.ControlArea + filePointer) & ~0xFull;		// (an _EX_FAST_REF: a count in the low bits)
		if (vad.FileObject && fileName >= 0)
			vad.FileName = m_Objects.ReadUnicodeString(vad.FileObject + fileName);
	}
	return tree;
}

ULONG64 KernelVadAnalyzer::FindReadable(ULONG64 start, ULONG64 end, ULONG64& searched) const {
	constexpr ULONGLONG MaxTime = 3000;		// msec
	constexpr ULONG64 PageSize = 1ull << PageShift;
	const auto began = ::GetTickCount64();
	searched = 0;
	for (auto address = start; address <= end; ) {
		BYTE value;
		ULONG read = 0;
		if (SUCCEEDED(Data()->ReadVirtual(address, &value, 1, &read)) && read == 1)
			return address;
		auto next = (address & ~(PageSize - 1)) + PageSize;
		if (next <= address)
			break;
		address = next;
		searched = address - start;
		if (::GetTickCount64() - began > MaxTime)
			break;
	}
	return 0;
}

CString DebugX::Analysis::VadKindName(const KernelVad& vad) {
	if (!vad.HasFlags)
		return L"?";
	switch (vad.Type) {
		case VadType::None: return vad.Private ? L"Private" : vad.FileObject ? L"Mapped File" : L"Pagefile Section";
		case VadType::DevicePhysicalMemory: return L"Physical Memory";
		case VadType::ImageMap: return L"Image";
		case VadType::Awe: return L"AWE";
		case VadType::WriteWatch: return L"Write Watch";
		case VadType::LargePages: return L"Large Pages";
		case VadType::RotatePhysical: return L"Rotate Physical";
		case VadType::LargePageSection: return L"Large Page Section";
	}
	return L"?";
}

CString DebugX::Analysis::VadProtectionName(ULONG protection) {
	// (MM_PROTECTION_MASK: the low three bits; then no cache, guard, or both: write combine -- but with no access at all
	// those mean something else: 0x18 is a range that cannot be accessed)
	static const PCWSTR names[] = {
		L"NOACCESS", L"READONLY", L"EXECUTE", L"EXECUTE_READ", L"READWRITE", L"WRITECOPY", L"EXECUTE_READWRITE", L"EXECUTE_WRITECOPY"
	};
	CString name(names[protection & 7]);
	if (protection & 7) {
		switch (protection >> 3 & 3) {
			case 1: name += L" | NOCACHE"; break;
			case 2: name += L" | GUARD"; break;
			case 3: name += L" | WRITECOMBINE"; break;
		}
	}
	return name;
}
